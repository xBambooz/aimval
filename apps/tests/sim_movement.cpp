#include <doctest/doctest.h>

#include "av/net/client_types.hpp"
#include "av/sim/movement.hpp"
#include "av/sim/weapons.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace {

using namespace av::sim;
namespace fs = std::filesystem;

const auto upstreamRules = fs::path(AV_TEST_SOURCE) / "data/rulesets/upstream.json";

CollisionWorld flat_world(float extent = 10)
{
    const glm::vec3 a{-extent, 0, -extent};
    const glm::vec3 b{-extent, 0, extent};
    const glm::vec3 c{extent, 0, extent};
    const glm::vec3 d{extent, 0, -extent};
    const std::array<Triangle, 2> floor{{{a, b, c}, {a, c, d}}};
    return CollisionWorld(floor);
}

void quad(std::vector<Triangle>& triangles, glm::vec3 a, glm::vec3 b,
          glm::vec3 c, glm::vec3 d)
{
    triangles.push_back({a, b, c});
    triangles.push_back({a, c, d});
}

double ground_speed(const PlayerState& player)
{
    return std::hypot(player.velocity.x, player.velocity.z);
}

PlayerState run_from_rest(const MovementRules& rules, int ticks, const CollisionWorld& world)
{
    PlayerState player;
    MovementInput input;
    input.forward = 1;
    const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    for (int tick = 0; tick < ticks; ++tick) {
        rules.step(player, input, world, modifiers);
    }
    return player;
}

MovementRules provisional_calibration()
{
    auto doc = MovementRules::load(upstreamRules).document();
    doc["base"]["accel"] = 40.0;
    doc["base"]["braking"] = 25.0;
    doc["minFrictionWhileMoving"] = false;
    return MovementRules::from_json(doc);
}

}

TEST_CASE("Movement profiles replay at 128 Hz and leave the base rules unchanged")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto world = flat_world();
    MovementInput input{};
    input.forward = 1;
    MovementModifiers base{rules.weapon_run_speed("vandal")};
    MovementModifiers profile = base;
    auto hull = rules.capsule();
    hull.radius *= .6;
    hull.halfHeight *= .75;
    profile.shape = &hull;
    profile.gravityScale = .4;
    profile.airAccel = 0;
    profile.airSpeedLimit = 0;
    PlayerState server;
    server.position.y = 20;
    server.grounded = false;
    auto vanilla = server;
    auto predicted = server;
    static_assert(tick_rate == 128);
    for (int tick = 1; tick <= tick_rate; ++tick) {
        rules.step(server, input, world, profile);
        rules.step(vanilla, input, world, base);
        if (tick == 63) predicted = server;
    }
    for (int tick = 64; tick <= tick_rate; ++tick) rules.step(predicted, input, world, profile);
    CHECK(predicted.position == server.position);
    CHECK(predicted.velocity == server.velocity);
    CHECK(ground_speed(server) == 0);
    CHECK(ground_speed(vanilla) > 0);
    CHECK(server.position.y > vanilla.position.y);
    CHECK(rules.capsule().radius > hull.radius);

    PlayerState jumping;
    jumping.grounded = true;
    profile.gravityScale = 0;
    profile.jumpVelocity = 8.0;
    input.jump = true;
    rules.step(jumping, input, world, profile);
    CHECK(jumping.velocity.y == doctest::Approx(8.0));
}

TEST_CASE("Fixed ticks carry fractional time and cap backlogs")
{
    TickAccumulator timer;
    CHECK(timer.advance(0.25 * tick_seconds) == 0);
    CHECK(timer.alpha() == 0.25);
    CHECK(timer.advance(2.5 * tick_seconds) == 2);
    CHECK(timer.alpha() == 0.75);
    CHECK(timer.advance(100 * tick_seconds) == 8);
    CHECK(timer.alpha() == 0.75);
    timer.reset();
    CHECK(timer.alpha() == 0);
}

TEST_CASE("Player clips against humanoid blockers")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto world = flat_world();
    const std::array blockers{MovementBlocker{{0, 0, -1}, 1}};
    MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    modifiers.blockers = blockers;
    MovementInput input;
    input.forward = 1;
    PlayerState player;
    for (int i = 0; i < 128; ++i) rules.step(player, input, world, modifiers);
    CHECK(player.position.z >= doctest::Approx(-.38).epsilon(.001));
    CHECK(std::abs(player.velocity.z) < .001);
    PlayerState above;
    above.position.y = 3;
    above.position.z = -.3;
    above.grounded = false;
    for (int i = 0; i < 16; ++i) rules.step(above, input, world, modifiers);
    CHECK(above.position.z < -.38);
}

TEST_CASE("Packed player input uses the movement step and camera interpolation")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto world = flat_world();
    const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    PlayerState player;
    PlayerInput input;
    input.moveAxes[0] = 127;
    input.yaw = 16384;
    input.buttons = static_cast<std::uint32_t>(MoveButton::walk);
    for (int i = 0; i < 100; ++i) {
        rules.step(player, input, world, modifiers);
    }
    CHECK(player.position.x < 0);
    CHECK(std::abs(player.position.z) < 1e-12);
    CHECK(player.velocity.x == doctest::Approx(-5.4 * 0.6));
    CHECK(player.grounded);

    const auto previous = player;
    input.buttons = static_cast<std::uint32_t>(MoveButton::jump);
    rules.step(player, input, world, modifiers);
    CHECK_FALSE(player.grounded);
    CHECK(player.position.y > previous.position.y);
    CHECK(player.view.yaw == std::numbers::pi / 2);
    const auto pose = rules.interpolate(previous, player, 0.5);
    CHECK(pose.feet.y == doctest::Approx((previous.position.y + player.position.y) / 2));
    CHECK(pose.eye.y - pose.feet.y == doctest::Approx(1.74));
}

TEST_CASE("Movement render pose interpolates position and crouch")
{
    const auto rules = MovementRules::load(upstreamRules);
    PlayerState previous;
    PlayerState current;
    previous.position = {2, 4, 6};
    current.position = {6, 8, 10};
    previous.crouchAmount = 0;
    current.crouchAmount = 1;
    const auto pose = rules.interpolate(previous, current, 0.25);
    CHECK(pose.feet.x == doctest::Approx(3));
    CHECK(pose.feet.y == doctest::Approx(5));
    CHECK(pose.feet.z == doctest::Approx(7));
    CHECK(pose.crouch == doctest::Approx(0.25));
}

TEST_CASE("ADS ground speed uses equipped and zoom movement ratios")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto weapons = WeaponRules::load(upstreamRules.parent_path() / "upstream-weapons.json",
                                           upstreamRules);
    const auto world = flat_world(100);
    struct Row {
        const char* weapon;
        double run;
        double zoom;
    };
    // VALORANT 13.09 equippable defaults: AlwaysMovementRatio and ZoomedMovementRatio.
    constexpr Row rows[] = {
        {"vandal", 5.4, .76}, {"phantom", 5.4, .76}, {"bulldog", 5.4, .76},
        {"guardian", 5.4, .76}, {"warden", 5.4, .76}, {"headhunter", 5.4, .76},
        {"spectre", 5.7375, .76}, {"stinger", 5.7375, .76},
        {"ares", 5.13, .76}, {"odin", 5.13, .76},
        {"marshal", 5.4, .9}, {"outlaw", 5.4, .8},
        {"operator", 5.13, .72}, {"tourdeforce", 5.13, .72},
    };
    for (const auto& row : rows) {
        CAPTURE(row.weapon);
        const auto& weapon = weapons.weapon(row.weapon);
        REQUIRE_FALSE(weapon.levels.empty());
        CHECK(weapon.runSpeed == doctest::Approx(row.run));
        CHECK(rules.weapon_run_speed(row.weapon) == weapon.runSpeed);
        for (int level = 1; level <= static_cast<int>(weapon.levels.size()); ++level) {
            auto gun = equip_weapon(weapon);
            update_weapon_zoom(gun, weapon, level);
            const auto zoom = weapon_movement_ratio(gun, weapon);
            REQUIRE(zoom == doctest::Approx(row.zoom));
            for (const double gait : {1.0, .6, .35}) {
                CAPTURE(level);
                CAPTURE(gait);
                PlayerState player;
                const MovementInput input{.forward = 1, .crouch = gait == .35, .walk = gait == .6};
                for (int i = 0; i < 256; ++i)
                    rules.step(player, input, world, {weapon.runSpeed, zoom});
                CHECK(ground_speed(player) == doctest::Approx(row.run * row.zoom * gait));
            }
            CHECK(weapon_movement_ratio(gun, weapon) == doctest::Approx(row.zoom));
            update_weapon_zoom(gun, weapon, 0);
            CHECK(weapon_movement_ratio(gun, weapon) == 1.0);
        }
    }
}

TEST_CASE("Releasing WASD follows the pinned run stopping curve")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto world = flat_world();
    // Pinned upstream knife curve, sampled after each released 128 Hz tick.
    // Vandal scales speed and braking by 0.8, so both stop on tick 19 (148.4375 ms).
    // These are simulation results, not measured Valorant calibration.
    constexpr std::array knifeCurve{
        6.26513671875, 5.798266410827637, 5.34872136823833,
        4.915858661213861, 4.4990592187078775, 4.09772694301364,
        3.7112878572377435, 3.3391892844105615, 2.9808990570593883,
        2.635904756113825, 2.3037129780549135, 1.983848629259907,
        1.675854246533465, 1.371166746533465, 1.066479246533465,
        0.7617917465334649, 0.45710424653346493, 0.15241674653346493, 0.0};
    for (const auto weapon : {"vandal", "melee"}) {
        const double runSpeed = weapon == std::string_view("vandal") ? 5.4 : 6.75;
        REQUIRE(rules.weapon_run_speed(weapon) == runSpeed);
        const MovementModifiers modifiers{runSpeed};
        for (const auto axes : {std::array<std::int8_t, 2>{127, 0},
                                std::array<std::int8_t, 2>{-127, 0},
                                std::array<std::int8_t, 2>{0, 127},
                                std::array<std::int8_t, 2>{0, -127}}) {
            for (const bool packed : {false, true}) {
                INFO(weapon, " forward=", int(axes[0]), " strafe=", int(axes[1]),
                     " packed=", packed);
                PlayerState player;
                const auto step = [&](std::array<std::int8_t, 2> move) {
                    if (packed) {
                        PlayerInput input;
                        input.moveAxes = move;
                        rules.step(player, input, world, modifiers);
                    } else {
                        MovementInput input;
                        input.forward = move[0] / 127.0;
                        input.strafe = move[1] / 127.0;
                        rules.step(player, input, world, modifiers);
                    }
                };
                for (int tick = 0; tick < 100; ++tick) {
                    step(axes);
                }
                REQUIRE(std::hypot(player.velocity.x, player.velocity.z)
                        == doctest::Approx(runSpeed));
                const auto direction = player.velocity / runSpeed;
                for (std::size_t tick = 0; tick < knifeCurve.size(); ++tick) {
                    INFO("release tick=", tick + 1);
                    const auto previous = player;
                    step({0, 0});
                    const double expected = knifeCurve[tick] * (runSpeed / 6.75);
                    CHECK(player.velocity.x == doctest::Approx(direction.x * expected).epsilon(1e-12));
                    CHECK(player.velocity.z == doctest::Approx(direction.z * expected).epsilon(1e-12));
                    CHECK(player.grounded);
                    CHECK(player.stationaryTicks == (expected == 0 ? 1 : 0));
                    CHECK(player.position.x - previous.position.x
                          == doctest::Approx(player.velocity.x * tick_seconds).epsilon(1e-12));
                    CHECK(player.position.z - previous.position.z
                          == doctest::Approx(player.velocity.z * tick_seconds).epsilon(1e-12));
                }
                CHECK(knifeCurve.size() * tick_seconds * 1000 == 148.4375);
                const auto stopped = player.position;
                step({0, 0});
                CHECK(player.position == stopped);
                CHECK(player.stationaryTicks == 2);
            }
        }
    }
}

TEST_CASE("Custom calibration reaches the Vandal run speed on the calibrated ramp")
{
    const auto upstream = MovementRules::load(upstreamRules);
    const auto rules = provisional_calibration();
    for (const auto weapon : {"melee", "bladestorm", "classic", "spectre", "stinger", "frenzy",
                              "ghost", "bandit", "vandal", "phantom", "bulldog", "headhunter",
                              "sheriff", "guardian", "warden", "marshal", "outlaw", "shorty",
                              "tourdeforce", "operator", "ares", "odin", "bucky", "judge"}) {
        CHECK(rules.weapon_run_speed(weapon) == upstream.weapon_run_speed(weapon));
    }
    const double vandal = rules.weapon_run_speed("vandal");
    CHECK(tick_rate == 128);
    CHECK(vandal == 5.4);

    const auto world = flat_world();
    const MovementModifiers modifiers{vandal};
    PlayerState player;
    MovementInput input;
    input.forward = 1;
    int ninety = 0;
    for (int tick = 1; tick <= 42; ++tick) {
        rules.step(player, input, world, modifiers);
        if (ninety == 0 && ground_speed(player) >= 0.9 * vandal) {
            ninety = tick;
        }
        CHECK(ground_speed(player) < vandal);
    }
    CHECK(ninety == 34);
    rules.step(player, input, world, modifiers);
    CHECK(ground_speed(player) == doctest::Approx(vandal).epsilon(1e-12));
    CHECK(43 * tick_seconds * 1000 == doctest::Approx(335.9375).epsilon(1e-12));
    for (int tick = 0; tick < 100; ++tick) {
        rules.step(player, input, world, modifiers);
    }
    CHECK(ground_speed(player) == doctest::Approx(vandal).epsilon(1e-12));

    PlayerState walker;
    MovementInput walk;
    walk.forward = 1;
    walk.walk = true;
    for (int tick = 0; tick < 200; ++tick) {
        rules.step(walker, walk, world, modifiers);
    }
    CHECK(ground_speed(walker) == doctest::Approx(0.6 * vandal).epsilon(1e-12));

    PlayerState croucher;
    MovementInput crouch;
    crouch.forward = 1;
    crouch.crouch = true;
    for (int tick = 0; tick < 200; ++tick) {
        rules.step(croucher, crouch, world, modifiers);
    }
    CHECK(ground_speed(croucher) == doctest::Approx(0.35 * vandal).epsilon(1e-12));
}

TEST_CASE("Custom calibration passive release and counter-strafe stop on the calibrated ticks")
{
    const auto rules = provisional_calibration();
    const auto world = flat_world();
    const double vandal = rules.weapon_run_speed("vandal");
    const MovementModifiers modifiers{vandal};
    const auto full_speed = [&] {
        PlayerState player = run_from_rest(rules, 60, world);
        REQUIRE(ground_speed(player) == doctest::Approx(vandal).epsilon(1e-12));
        return player;
    };

    PlayerState passive = full_speed();
    const MovementInput idle;
    int passive_ticks = 0;
    while (ground_speed(passive) > 0 && passive_ticks < 100) {
        rules.step(passive, idle, world, modifiers);
        ++passive_ticks;
    }
    CHECK(passive_ticks == 21);
    CHECK(passive_ticks * tick_seconds * 1000 == doctest::Approx(164.0625).epsilon(1e-12));
    CHECK(ground_speed(passive) == 0);

    PlayerState counter = full_speed();
    REQUIRE(counter.velocity.z < 0);
    MovementInput reverse;
    reverse.forward = -1;
    int counter_ticks = 0;
    while (counter.velocity.z < 0 && counter_ticks < 100) {
        rules.step(counter, reverse, world, modifiers);
        ++counter_ticks;
    }
    CHECK(counter_ticks == 16);
    CHECK(counter_ticks * tick_seconds * 1000 == doctest::Approx(125.0).epsilon(1e-12));
    CHECK(counter.velocity.z > 0);
    CHECK((passive_ticks - counter_ticks) * tick_seconds * 1000
          == doctest::Approx(39.0625).epsilon(1e-12));
}

TEST_CASE("Custom calibration edge peek reaches 3 m/s inside the first 150 ms")
{
    const auto rules = provisional_calibration();
    const auto world = flat_world();
    const double vandal = rules.weapon_run_speed("vandal");
    const MovementModifiers modifiers{vandal};
    PlayerState player;
    MovementInput input;
    input.forward = 1;
    double distance = 0;
    for (int tick = 1; tick <= 19; ++tick) {
        rules.step(player, input, world, modifiers);
        distance += ground_speed(player) * tick_seconds;
        if (tick == 15) {
            CHECK(ground_speed(player) == doctest::Approx(2.9164).epsilon(1e-3));
        }
        if (tick == 16) {
            CHECK(ground_speed(player) > 3.0);
        }
        CHECK(ground_speed(player) < vandal);
    }
    CHECK(distance == doctest::Approx(0.3001).epsilon(1e-3));
    for (int tick = 19; tick < 43; ++tick) {
        rules.step(player, input, world, modifiers);
        distance += ground_speed(player) * tick_seconds;
    }
    CHECK(ground_speed(player) == doctest::Approx(vandal).epsilon(1e-12));
    CHECK(distance == doctest::Approx(1.1660).epsilon(1e-3));
}

TEST_CASE("Custom calibration min friction switch keeps the upstream floor by default")
{
    const auto valorant = provisional_calibration();
    const auto world = flat_world();
    const fs::path dir = AV_TEST_SCRATCH;
    fs::create_directories(dir);
    const auto patch = dir / "valorant-default-friction-floor.json";
    std::ofstream(patch) << R"({"base":{"accel":40.0,"braking":25.0}})";
    const auto defaultFloor = MovementRules::load(upstreamRules, patch);

    const auto early = [&](const MovementRules& rules) {
        return run_from_rest(rules, 2, world);
    };
    CHECK(ground_speed(early(defaultFloor)) == doctest::Approx(0.44375).epsilon(1e-6));
    CHECK(ground_speed(early(valorant)) == doctest::Approx(0.490723).epsilon(1e-6));
    CHECK(ground_speed(early(defaultFloor)) < ground_speed(early(valorant)));

    int default_ticks = 0;
    PlayerState default_player;
    MovementInput input;
    input.forward = 1;
    const double vandal = defaultFloor.weapon_run_speed("vandal");
    const MovementModifiers modifiers{vandal};
    while (ground_speed(default_player) < vandal && default_ticks < 100) {
        defaultFloor.step(default_player, input, world, modifiers);
        ++default_ticks;
    }
    CHECK(default_ticks == 44);
}

TEST_CASE("Replaying the same packed inputs gives bit-identical player state")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto world = flat_world();
    const MovementModifiers modifiers{rules.weapon_run_speed("phantom")};
    const auto run = [&] {
        PlayerState player;
        for (int tick = 0; tick < 400; ++tick) {
            PlayerInput input;
            input.tick = static_cast<std::uint64_t>(tick);
            input.moveAxes = {static_cast<std::int8_t>(tick % 90 < 60 ? 127 : -50),
                              static_cast<std::int8_t>((tick / 7) % 2 ? 127 : -127)};
            input.yaw = static_cast<std::uint16_t>(tick * 97);
            input.pitch = static_cast<std::int16_t>((tick % 50) * 31 - 700);
            std::uint32_t buttons = 0;
            buttons |= tick % 130 == 20 ? static_cast<std::uint32_t>(MoveButton::jump) : 0;
            buttons |= tick % 200 > 150 ? static_cast<std::uint32_t>(MoveButton::crouch) : 0;
            input.buttons = buttons;
            rules.step(player, input, world, modifiers);
        }
        return player;
    };
    const auto first = run();
    const auto second = run();
    const auto same = [](double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; };
    CHECK(same(first.position.x, second.position.x));
    CHECK(same(first.position.y, second.position.y));
    CHECK(same(first.position.z, second.position.z));
    CHECK(same(first.velocity.x, second.velocity.x));
    CHECK(same(first.velocity.y, second.velocity.y));
    CHECK(same(first.velocity.z, second.velocity.z));
    CHECK(same(first.crouchAmount, second.crouchAmount));
    CHECK(first.grounded == second.grounded);
    CHECK(first.stationaryTicks == second.stationaryTicks);
    CHECK(std::isfinite(first.position.x));
}

TEST_CASE("The simulation sources avoid std::lerp and fused multiply add calls")
{
    std::size_t files = 0;
    for (const auto& entry : fs::recursive_directory_iterator(fs::path(AV_TEST_SOURCE) / "engine/sim")) {
        const auto extension = entry.path().extension();
        if (extension != ".cpp" && extension != ".hpp") {
            continue;
        }
        std::ifstream file(entry.path(), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(file)), {});
        INFO(entry.path().string());
        CHECK(text.find("std::lerp") == std::string::npos);
        CHECK(text.find("std::fma") == std::string::npos);
        CHECK(text.find("fmaf(") == std::string::npos);
        ++files;
    }
    CHECK(files > 0);
}

TEST_CASE("Movement overrides inherit omitted nested keys and weapon speeds")
{
    const fs::path dir = AV_TEST_SCRATCH;
    fs::create_directories(dir);
    const auto patch = dir / "movement-override.json";
    std::ofstream(patch) << R"({"eye":{"stand":1.9},"weaponRunSpeeds":{"vandal":4.8}})";
    const auto rules = MovementRules::load(upstreamRules, patch);
    CHECK(rules.weapon_run_speed("vandal") == 4.8);
    CHECK(rules.weapon_run_speed("classic") == 5.7375);
    PlayerState player;
    CHECK(rules.interpolate(player, player, 1).eye.y == 1.9);
    player.crouchAmount = 1;
    CHECK(rules.interpolate(player, player, 1).eye.y == doctest::Approx(1.36));
}

TEST_CASE("Player grabs a rope, climbs and jumps off")
{
    const auto rules = MovementRules::load(upstreamRules);
    auto world = flat_world();
    MapRope rope;
    rope.label = "Test_Rope";
    rope.points = {{0, 0, -2}, {0, 3, -2}};
    world.add_rope(rope);
    const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    PlayerState player;
    MovementInput input;

    const auto hint = rules.rope_hint(player, world, input);
    CHECK(hint.available);
    CHECK_FALSE(hint.attached);
    CHECK(hint.label == "Test_Rope");

    // The source data holds use for at least 0.6 s after grabbing, so attach on the held
    // button and release it before climbing.
    input.use = true;
    rules.step(player, input, world, modifiers);
    CHECK(player.ropeIndex == 0);
    CHECK_FALSE(player.grounded);
    CHECK(rules.rope_hint(player, world, input).attached);
    input.use = false;
    const double startY = player.position.y;
    input.forward = 1;
    for (int tick = 0; tick < 32; ++tick) rules.step(player, input, world, modifiers);
    CHECK(player.position.y > startY);
    CHECK(player.ropeSpeed > 0);
    CHECK(player.ropeT > 0);

    input.jump = true;
    rules.step(player, input, world, modifiers);
    CHECK(player.ropeIndex == -1);
    CHECK_FALSE(player.grounded);
    CHECK(player.velocity.y > 0);
}

TEST_CASE("Rope jump uses view heading and an immediate detach cannot steal the grab tick")
{
    const auto rules = MovementRules::load(upstreamRules);
    auto world = flat_world();
    MapRope rope;
    rope.points = {{0, 0, -2}, {0, 3, -2}};
    rope.minAttachSeconds = 0;
    world.add_rope(rope);

    PlayerState player;
    player.crouchAmount = .5;
    MovementInput input{.use = true};
    const auto eye = rules.interpolate(player, player, 1).eye;
    rules.step(player, input, world, {});
    REQUIRE(player.ropeIndex == 0);
    CHECK(rules.interpolate(player, player, 1).eye.y == doctest::Approx(eye.y));
    rules.step(player, MovementInput{.use = true}, world, {});
    CHECK(player.ropeIndex == -1);

    player = {};
    rules.step(player, input, world, {});
    REQUIRE(player.ropeIndex == 0);
    rules.step(player, MovementInput{.jump = true}, world, {});
    CHECK(player.ropeIndex == -1);
    CHECK(player.velocity.y > 0);
    CHECK(player.velocity.z < 0);
    CHECK(player.velocity.x == doctest::Approx(0));

    player.ropeIndex = 0;
    const double vertical = player.velocity.y;
    rules.step(player, MovementInput{}, flat_world(), {});
    CHECK(player.ropeIndex == -1);
    CHECK(player.velocity.y == doctest::Approx(vertical - rules.gravity() * tick_seconds));
}

TEST_CASE("PlayerInput use button grabs a rope")
{
    const auto rules = MovementRules::load(upstreamRules);
    auto world = flat_world();
    MapRope rope;
    rope.points = {{0, 0, -2}, {0, 3, -2}};
    world.add_rope(rope);
    PlayerState player;
    PlayerInput input;
    input.yaw = 0;
    input.pitch = 0;
    input.buttons = static_cast<std::uint32_t>(MoveButton::use);
    rules.step(player, input, world, MovementModifiers{});
    CHECK(player.ropeIndex == 0);
    CHECK_FALSE(player.grounded);
}

TEST_CASE("Rope attach volume and minimum times gate grabbing and dropping")
{
    const auto rules = MovementRules::load(upstreamRules);
    auto world = flat_world();
    MapRope rope;
    rope.points = {{0, 0, -2}, {0, 3, -2}};
    rope.attachVolume.valid = true;
    rope.attachVolume.center = {0, 1, 0};
    rope.attachVolume.half = {1, 2, 2};
    rope.minAttachSeconds = 0.6;
    rope.minDetachSeconds = 0;
    rope.runSpeed = 0; // Stay on the rope while the drop gate is checked.
    world.add_rope(rope);
    const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};

    PlayerState outside;
    outside.position = {2, 0, 0};
    MovementInput input;
    CHECK_FALSE(rules.rope_hint(outside, world, input).available);

    PlayerState player;
    input.use = true;
    rules.step(player, input, world, modifiers);
    CHECK(player.ropeIndex == 0);
    int ticksOnRope = 1;
    for (int tick = 0; tick < 30; ++tick) {
        rules.step(player, input, world, modifiers);
        ++ticksOnRope;
    }
    CHECK(player.ropeIndex == 0);
    while (player.ropeIndex == 0 && ticksOnRope < 200) {
        rules.step(player, input, world, modifiers);
        ++ticksOnRope;
    }
    CHECK(player.ropeIndex == -1);
    // 0.6 s of attached ticks (77 at 128 Hz) gates the drop, counted from the grab tick.
    CHECK(ticksOnRope >= 75);
    CHECK(ticksOnRope <= 90);
    input.use = false;
    for (int i = 0; i < 77; ++i) rules.step(player, input, world, modifiers);
    CHECK(player.ropeTicks == 77);
}

TEST_CASE("Automatic rope carries riders forward and blocks midair exits")
{
    const auto rules = MovementRules::load(upstreamRules);
    auto world = flat_world();
    MapRope rope;
    rope.points = {{0, 1, -2}, {0, 1, -20}};
    rope.automatic = true;
    rope.detachAnywhere = false;
    world.add_rope(rope);
    PlayerState player;
    MovementInput input;
    input.use = true;
    rules.step(player, input, world, MovementModifiers{});
    REQUIRE(player.ropeIndex == 0);
    input.jump = true;
    input.forward = -1;
    for (int i = 0; i < 90; ++i) rules.step(player, input, world, MovementModifiers{});
    CHECK(player.ropeIndex == 0);
    CHECK(player.ropeT > 0);
    input = {};
    for (int i = 0; i < 400 && player.ropeIndex >= 0; ++i)
        rules.step(player, input, world, MovementModifiers{});
    CHECK(player.ropeIndex == -1);
    CHECK(player.position.z == doctest::Approx(-20));
}

TEST_CASE("Named movement rulesets match upstream movement")
{
    const auto rulesets = fs::path(AV_TEST_SOURCE) / "data/rulesets";
    const auto valorant = MovementRules::load_ruleset(rulesets, "valorant");
    const auto upstream = MovementRules::load_ruleset(rulesets, "upstream");
    CHECK(valorant.min_friction_while_moving());
    CHECK(upstream.min_friction_while_moving());
    CHECK(valorant.document().at("base").at("accel").get<double>() == 36.75);
    CHECK(upstream.document().at("base").at("accel").get<double>() == 36.75);
    CHECK(upstream.document().at("base").at("braking").get<double>() == 30);
    CHECK(valorant.document().at("base") == upstream.document().at("base"));

    const auto world = flat_world();
    const auto valorantRamp = run_from_rest(valorant, 16, world);
    const auto upstreamRamp = run_from_rest(upstream, 16, world);
    CHECK(ground_speed(valorantRamp) == doctest::Approx(ground_speed(upstreamRamp)));
    auto current = valorantRamp;
    auto reference = upstreamRamp;
    for (const int forward : {0, -1, 1, 0}) {
        MovementInput input;
        input.forward = forward;
        for (int tick = 0; tick < 24; ++tick) {
            valorant.step(current, input, world, {5.4});
            upstream.step(reference, input, world, {5.4});
            REQUIRE(current.velocity == reference.velocity);
            REQUIRE(current.position == reference.position);
        }
    }
    CHECK_THROWS_AS(static_cast<void>(MovementRules::load_ruleset(rulesets, "bogus")),
                    std::invalid_argument);
}

TEST_CASE("Air crouch lifts feet without changing the jump arc or dropping the camera")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto world = flat_world();
    PlayerState standing, tucked;
    double peak = 0;
    for (int tick = 0; tick < 48; ++tick) {
        rules.step(standing, MovementInput{.jump = tick == 0}, world, {});
        rules.step(tucked, MovementInput{.jump = tick == 0, .crouch = tick > 0}, world, {});
        peak = std::max(peak, tucked.position.y);
        CHECK(tucked.position.y - standing.position.y == doctest::Approx(.4 * tucked.crouchAmount));
        CHECK(rules.interpolate(tucked, tucked, 1).eye.y ==
              doctest::Approx(standing.position.y + 1.74 + .02 * tucked.crouchAmount));
    }
    CHECK(standing.jumpHighY == doctest::Approx(1.15).epsilon(.001));
    CHECK(peak == doctest::Approx(1.55).epsilon(.001));
    CHECK(tucked.jumpHighY - tucked.jumpStartY == doctest::Approx(standing.jumpHighY));
    for (int tick = 0; tick < 36; ++tick) {
        rules.step(standing, MovementInput{}, world, {});
        rules.step(tucked, MovementInput{}, world, {});
    }
    CHECK(tucked.crouchAmount == 0);
    CHECK(tucked.position.y == doctest::Approx(standing.position.y));
    CHECK(tucked.jumpHighY == doctest::Approx(standing.jumpHighY));
}

TEST_CASE("Releasing crouch above a floor waits for landing and then checks headroom")
{
    const auto rules = MovementRules::load(upstreamRules);
    std::vector<Triangle> triangles;
    quad(triangles, {-2, 0, -2}, {-2, 0, 2}, {2, 0, 2}, {2, 0, -2});
    quad(triangles, {-2, 1.7f, -2}, {2, 1.7f, -2}, {2, 1.7f, 2}, {-2, 1.7f, 2});
    const CollisionWorld world(triangles);
    PlayerState player;
    player.position.y = .005;
    player.velocity.y = -1;
    player.grounded = false;
    player.crouchAmount = 1;
    rules.step(player, MovementInput{}, world, {});
    REQUIRE(player.grounded);
    CHECK(player.crouchAmount == 1);
    rules.step(player, MovementInput{}, world, {});
    CHECK(player.crouchAmount == 1);
    const auto landed = player;
    rules.step(player, MovementInput{}, flat_world(), {});
    CHECK(player.position.y == doctest::Approx(landed.position.y));
    CHECK(player.crouchAmount < 1);
    CHECK(rules.interpolate(landed, player, 1).eye.y - rules.interpolate(landed, player, 0).eye.y
          == doctest::Approx(.38 * tick_seconds / .275));
}

TEST_CASE("Ascent Mid Top ramp wall to green crate requires an airborne tuck")
{
    const auto path = fs::path(AV_TEST_SOURCE) / ".upstream/open-aim/app/site/aim-maps/ascent.collision.json";
    if (!fs::exists(path)) return;
    const auto world = CollisionWorld::load_map(path, {}, true);
    const auto rules = MovementRules::load(upstreamRules);
    const MovementModifiers modifiers{rules.weapon_run_speed("melee")};
    for (const bool tuck : {false, true}) {
        PlayerState player;
        // Leave from the wall tread, before the outermost edge can catch the crate lip.
        player.position = {-25.1, 4.5001, -21.78};
        player.velocity = {.8, 0, -6.7};
        rules.step(player, MovementInput{.forward = 1}, world, modifiers);
        REQUIRE(player.grounded);
        REQUIRE(player.position.y == doctest::Approx(4.5001));
        for (int tick = 0; tick < tick_rate; ++tick) {
            rules.step(player, MovementInput{.forward = 1, .jump = tick == 0,
                                            .crouch = tuck && tick > 0}, world, modifiers);
            if (player.grounded) break;
        }
        REQUIRE(player.grounded);
        if (tuck) CHECK(player.position.y == doctest::Approx(6.0001));
        else CHECK(player.position.y == doctest::Approx(4.0001).epsilon(.0001));
    }
}

TEST_CASE("Player jump keeps its height against a triangulated ledge or wall")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto& capsule = rules.capsule();
    const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    const auto jump = [&](const CollisionWorld& world, double forward, double strafe) {
        PlayerState player;
        player.position = {.13, 0, -1 + capsule.radius};
        MovementInput input;
        input.forward = forward;
        input.strafe = strafe;
        double peak = 0;
        for (int tick = 0; tick < 128; ++tick) {
            input.jump = tick == 0;
            rules.step(player, input, world, modifiers);
            peak = std::max(peak, player.position.y);
            if (tick > 0 && player.grounded) break;
        }
        return std::pair{peak, player};
    };

    const auto clear = jump(flat_world(), 0, 0);
    REQUIRE(clear.second.grounded);
    for (const float height : {.5f, 2.f, 3.f}) {
        CAPTURE(height);
        std::vector<Triangle> triangles;
        quad(triangles, {-10, 0, -10}, {-10, 0, 10}, {10, 0, 10}, {10, 0, -10});
        quad(triangles, {-5, 0, -1}, {5, 0, -1}, {5, height, -1}, {-5, height, -1});
        quad(triangles, {-5, height, -5}, {-5, height, -1}, {5, height, -1}, {5, height, -5});
        const CollisionWorld world(triangles);
        for (const double strafe : {0., .5}) {
            CAPTURE(strafe);
            auto [peak, landed] = jump(world, 1, strafe);
            CHECK(peak == doctest::Approx(clear.first).epsilon(.001));
            CHECK(landed.grounded);
            if (height < clear.first) {
                CHECK(landed.position.y == doctest::Approx(height + .0001));
                const MovementInput forward{1, 0, landed.view, false, false, false};
                for (int tick = 0; tick < 24; ++tick) {
                    rules.step(landed, forward, world, modifiers);
                }
                CHECK(landed.grounded);
                CHECK(landed.position.y == doctest::Approx(height + .0001));
            } else {
                CHECK(landed.position.y < .001);
                CHECK(landed.position.z >= -1 + capsule.radius);
            }
            if (strafe > 0) CHECK(landed.position.x > .2);
        }
    }
}

TEST_CASE("Player head bump under a ceiling ends upward movement and lands sooner")
{
    const auto rules = MovementRules::load(upstreamRules);
    const double headHeight = 2 * rules.capsule().halfHeight;
    struct JumpRun {
        int contactTick = -1;
        int fallingTick = -1;
        int landTick = -1;
        double maxY = 0;
    };
    const auto jump = [&](const CollisionWorld& world, double ceilingY) {
        JumpRun run;
        PlayerState player;
        const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
        for (int tick = 0; tick < 256; ++tick) {
            MovementInput input;
            input.jump = tick == 0;
            rules.step(player, input, world, modifiers);
            run.maxY = std::max(run.maxY, player.position.y);
            if (ceilingY > 0 && run.contactTick < 0
                && player.position.y + headHeight >= ceilingY - 1e-3) {
                run.contactTick = tick;
            }
            if (run.contactTick >= 0 && tick > run.contactTick && tick <= run.contactTick + 2
                && player.velocity.y < 0 && run.fallingTick < 0) {
                run.fallingTick = tick;
            }
            if (tick > 0 && player.grounded && run.landTick < 0) {
                run.landTick = tick;
                break;
            }
        }
        return run;
    };
    const auto free = jump(flat_world(), 0);
    REQUIRE(free.landTick > 0);
    REQUIRE(free.contactTick < 0);

    const double ceilingY = headHeight + 0.3;
    std::vector<Triangle> triangles;
    quad(triangles, {-10, 0, -10}, {-10, 0, 10}, {10, 0, 10}, {10, 0, -10});
    quad(triangles, {-10, ceilingY, -10}, {-10, ceilingY, 10},
         {10, ceilingY, 10}, {10, ceilingY, -10});
    const CollisionWorld ceilingWorld(triangles);
    const auto bumped = jump(ceilingWorld, ceilingY);
    INFO("contact=", bumped.contactTick, " falling=", bumped.fallingTick,
         " land=", bumped.landTick, " freeLand=", free.landTick);
    REQUIRE(bumped.contactTick >= 0);
    CHECK(bumped.maxY + headHeight <= ceilingY + 0.01);
    CHECK(bumped.fallingTick > bumped.contactTick);
    REQUIRE(bumped.fallingTick > 0);
    CHECK(bumped.fallingTick - bumped.contactTick <= 2);
    REQUIRE(bumped.landTick > 0);
    CHECK(bumped.landTick < free.landTick);
}

TEST_CASE("FModel 13.09 movement, crouch capsule, eye heights, and land-slow decay match")
{
    const auto rules = MovementRules::load(upstreamRules);
    CHECK(rules.weapon_run_speed("bladestorm") == doctest::Approx(6.75));
    const auto weapons = WeaponRules::load(upstreamRules.parent_path() / "upstream-weapons.json",
                                           upstreamRules);
    CHECK(weapons.weapon("bladestorm").runSpeed == rules.weapon_run_speed("bladestorm"));
    CHECK(rules.capsule().halfHeight == doctest::Approx(0.98));
    CHECK(rules.capsule().crouchedHalfHeight == doctest::Approx(0.78));
    CHECK(rules.capsule().half_height(0.0) == doctest::Approx(0.98));
    CHECK(rules.capsule().half_height(1.0) == doctest::Approx(0.78));

    // Standing and crouched eye heights derive from BasePawn offsets and CrouchTimeSeconds.
    PlayerState stand;
    CHECK(rules.interpolate(stand, stand, 1).eye.y == doctest::Approx(1.74));
    const auto world = flat_world();
    PlayerState crouch = stand;
    MovementInput crouchInput;
    crouchInput.crouch = true;
    for (int tick = 0; tick < 36; ++tick) {
        rules.step(crouch, crouchInput, world, {});
    }
    CHECK(crouch.crouchAmount == doctest::Approx(1.0));
    CHECK(rules.interpolate(crouch, crouch, 1).eye.y - crouch.position.y == doctest::Approx(1.36));

    // Player capsule shrinks during crouch (1.56 m) so the player passes under a 1.70 m ceiling
    // and stays crouched when releasing crouch until clearing the low ceiling.
    std::vector<Triangle> ventTris;
    quad(ventTris, {-10, 0, -10}, {-10, 0, 10}, {10, 0, 10}, {10, 0, -10});
    quad(ventTris, {-2, 1.70f, -4}, {-2, 1.70f, -1}, {2, 1.70f, -1}, {2, 1.70f, -4});
    quad(ventTris, {-2, 1.70f, -1}, {2, 1.70f, -1}, {2, 2.5f, -1}, {-2, 2.5f, -1});
    const CollisionWorld ventWorld(ventTris);

    PlayerState standingUnder;
    MovementInput walkForward;
    walkForward.forward = 1;
    for (int tick = 0; tick < 64; ++tick) {
        rules.step(standingUnder, walkForward, ventWorld, {rules.weapon_run_speed("vandal")});
    }
    // Standing capsule (height 1.96 m, top sphere center y = 1.54 m) hits the 1.70 m lip at
    // horizontal offset sqrt(0.42^2 - 0.16^2) ~= 0.388 m in front of z = -1.0.
    CHECK(standingUnder.position.z >= -1.0 + 0.38);

    PlayerState crouchedUnder;
    MovementInput crouchForward;
    crouchForward.forward = 1;
    crouchForward.crouch = true;
    for (int tick = 0; tick < 40; ++tick) {
        rules.step(crouchedUnder, {0, 0, {}, false, true, false, false}, ventWorld,
                   {rules.weapon_run_speed("vandal")});
    }
    REQUIRE(crouchedUnder.crouchAmount == doctest::Approx(1.0));
    for (int tick = 0; tick < 220; ++tick) {
        rules.step(crouchedUnder, crouchForward, ventWorld, {rules.weapon_run_speed("vandal")});
    }
    CHECK(crouchedUnder.position.z < -2.0);
    rules.step(crouchedUnder, walkForward, ventWorld, {rules.weapon_run_speed("vandal")});
    CHECK(crouchedUnder.crouchAmount == doctest::Approx(1.0));

    // JumpLandSlowMaxSpeedDecayRate (100 m/s^2) snaps speed down on landing slow vs 13 m/s^2.
    auto docNoLandDecay = rules.document();
    docNoLandDecay["jump"]["landSlowAboveMaxDecay"] = 13.0;
    const auto slowDecayRules = MovementRules::from_json(docNoLandDecay);

    auto run_land_slow = [&](const MovementRules& activeRules) {
        PlayerState p;
        p.position = {0, 0.0001, 0};
        p.grounded = false;
        p.jumpStartY = 0.0;
        p.jumpHighY = 1.15;
        p.velocity = {0, -1.0, -5.4};
        const MovementModifiers mods{activeRules.weapon_run_speed("vandal")};
        MovementInput input;
        input.forward = 1;
        for (int tick = 0; tick < 12; ++tick) {
            activeRules.step(p, input, world, mods);
        }
        return ground_speed(p);
    };
    CHECK(run_land_slow(rules) < run_land_slow(slowDecayRules));
    CHECK(run_land_slow(rules.openvaim_rules2()) == doctest::Approx(run_land_slow(slowDecayRules)));
}

TEST_CASE("Landing slow scales the fall distance curve by the share of the rise fallen")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto world = flat_world(100);
    const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    const auto land = [&](double startY, double highY) {
        PlayerState player;
        player.position = {0, 0.001, 0};
        player.velocity = {0, -1, 0};
        player.grounded = false;
        player.jumpStartY = startY;
        player.jumpHighY = highY;
        rules.step(player, MovementInput{}, world, modifiers);
        REQUIRE(player.grounded);
        return player.landSlowIntensity;
    };
    // CalculateJumpIntensity pops to the curve at 582 even after assigning the ratio at 554.
    CHECK(land(0, 1.15) == doctest::Approx(1).epsilon(0.001));
    CHECK(land(0, 0.5) == doctest::Approx(0.5).epsilon(0.001));
    CHECK(land(-0.65, 0.5) == doctest::Approx(0.5 * 0.5 / 1.15).epsilon(0.001));
    CHECK(land(0.5, 0.5) == doctest::Approx(0.5).epsilon(0.001));
    CHECK(land(0.04, 0.04) == 0);
}

TEST_CASE("Movement momentum trace covers crouch, jumps, hops and drops")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto world = flat_world(100);
    const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    std::ofstream trace;
    if (const char* path = std::getenv("AIMVAL_MOVEMENT_TRACE")) {
        trace.open(path);
        REQUIRE(trace.is_open());
        trace.precision(12);
        trace << "case,tick,jump,crouch,grounded,speed_mps,vertical_mps,feet_m,crouch_amount,"
                 "land_slow_intensity,land_slow_elapsed_s\n";
    }

    const auto step = [&](std::string_view label, int tick, PlayerState& player,
                          const MovementInput& input) {
        CAPTURE(label);
        CAPTURE(tick);
        PlayerInput packed;
        packed.moveAxes = {static_cast<std::int8_t>(input.forward * 127),
                           static_cast<std::int8_t>(input.strafe * 127)};
        if (input.jump) packed.buttons |= static_cast<std::uint32_t>(MoveButton::jump);
        if (input.crouch) packed.buttons |= static_cast<std::uint32_t>(MoveButton::crouch);
        av::net::PlayerState netPlayer;
        netPlayer.movement = player;
        const auto predicted = av::net::predict_movement(netPlayer, packed, rules, world, "vandal");
        rules.step(player, input, world, modifiers);
        CHECK(predicted.movement.velocity == player.velocity);
        CHECK(predicted.movement.position == player.position);
        CHECK(predicted.movement.grounded == player.grounded);
        CHECK(predicted.movement.crouchAmount == player.crouchAmount);
        CHECK(predicted.movement.landSlowIntensity == player.landSlowIntensity);
        if (trace.is_open()) {
            trace << label << ',' << tick << ',' << input.jump << ',' << input.crouch << ','
                  << player.grounded << ',' << ground_speed(player) << ',' << player.velocity.y
                  << ',' << player.position.y << ',' << player.crouchAmount << ','
                  << player.landSlowIntensity << ',' << player.landSlowElapsed << '\n';
        }
    };

    const MovementInput forward{1};
    auto crouchForward = forward;
    crouchForward.crouch = true;
    const auto running = run_from_rest(rules, 180, world);
    REQUIRE(ground_speed(running) == doctest::Approx(5.4));
    auto transition = running;
    step("run_to_crouch", 0, transition, crouchForward);
    CHECK(ground_speed(transition) < 5.4);
    CHECK(ground_speed(transition) > 5.4 * 0.35);
    CHECK(transition.crouchAmount == doctest::Approx(tick_seconds / 0.275));
    for (int tick = 1; tick < 150; ++tick) {
        step("run_to_crouch", tick, transition, crouchForward);
    }
    CHECK(transition.crouchAmount == 1);
    CHECK(ground_speed(transition) == doctest::Approx(5.4 * 0.35));
    const auto crouched = transition;
    for (int tick = 0; tick < 150; ++tick) {
        step("crouch_to_run", tick, transition, forward);
    }
    CHECK(transition.crouchAmount == 0);
    CHECK(ground_speed(transition) == doctest::Approx(5.4));

    const auto flight = [&](std::string_view label, PlayerState& player, MovementInput input,
                            int& tick) {
        const double takeoffY = player.position.y;
        input.jump = true;
        step(label, tick++, player, input);
        REQUIRE_FALSE(player.grounded);
        input.jump = false;
        for (int airTick = 0; airTick < tick_rate && !player.grounded; ++airTick) {
            step(label, tick++, player, input);
        }
        REQUIRE(player.grounded);
        return player.jumpHighY - takeoffY;
    };
    int tick = 0;
    PlayerState standing;
    CHECK(flight("standing_jump", standing, {}, tick) == doctest::Approx(1.15).epsilon(0.002));
    CHECK(ground_speed(standing) == 0);
    tick = 0;
    auto runningJump = running;
    CHECK(flight("running_jump", runningJump, forward, tick) == doctest::Approx(1.15).epsilon(0.002));
    CHECK(ground_speed(runningJump) == doctest::Approx(5.4));
    tick = 0;
    auto crouchJump = crouched;
    CHECK(flight("crouch_jump", crouchJump, crouchForward, tick)
          == doctest::Approx(1.15 * 0.975 * 0.975).epsilon(0.002));
    CHECK(ground_speed(crouchJump) == doctest::Approx(5.4 * 0.35));

    auto jump = forward;
    jump.jump = true;
    auto airborneCrouch = running;
    step("airborne_crouch", 0, airborneCrouch, jump);
    step("airborne_crouch", 1, airborneCrouch, crouchForward);
    CHECK_FALSE(airborneCrouch.grounded);
    CHECK(airborneCrouch.crouchAmount > 0);
    CHECK(ground_speed(airborneCrouch) == doctest::Approx(5.4));
    auto turn = forward;
    turn.forward = -1;
    step("airborne_counter_strafe", 2, airborneCrouch, turn);
    CHECK(ground_speed(airborneCrouch) < 5.4);

    for (const bool late : {false, true}) {
        const auto label = late ? "hops_one_tick_late" : "hops_first_grounded_tick";
        auto hopping = running;
        tick = 0;
        for (int hop = 0; hop < 5; ++hop) {
            if (late && hop > 0) step(label, tick++, hopping, forward);
            flight(label, hopping, forward, tick);
        }
        CHECK(ground_speed(hopping) == doctest::Approx(5.4));
    }

    PlayerState drop = running;
    drop.position.y += 0.4;
    drop.jumpStartY = drop.jumpHighY = drop.position.y;
    drop.grounded = false;
    tick = 0;
    while (!drop.grounded && tick < tick_rate) step("drop", tick++, drop, forward);
    REQUIRE(drop.grounded);
    CHECK(drop.landSlowIntensity == doctest::Approx(0.4).epsilon(0.001));
    CHECK(ground_speed(drop) == doctest::Approx(5.4));
    for (int recovery = 0; recovery < 75; ++recovery) step("drop", tick++, drop, forward);
    CHECK(drop.landSlowIntensity == 0);

    auto edge = running;
    edge.position.y += 0.001;
    edge.velocity.y = -1;
    edge.grounded = false;
    step("jump_edge_on_contact_tick", 0, edge, jump);
    REQUIRE(edge.grounded);
    step("jump_edge_on_contact_tick", 1, edge, forward);
    CHECK(edge.grounded);
}

TEST_CASE("High Gear airborne profile uses melee control on takeoff and restores ground sprint")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto world = flat_world(100);
    const auto melee = rules.weapon_run_speed("melee");
    const auto airCap = melee * rules.document().at("modes").at("air").at("maxSpeed").get<double>();
    MovementModifiers sprint{melee * 1.35};
    sprint.airborneRunSpeedOverride = melee;
    const MovementModifiers base{melee};
    const MovementModifiers legacy{melee * 1.35};
    MovementInput run{};
    run.forward = 1;
    PlayerState highGear;
    highGear.grounded = true;
    highGear.velocity.z = -sprint.weaponRunSpeed;
    auto ordinary = highGear;
    ordinary.velocity.z = -airCap;
    auto oldSprint = highGear;
    auto grounded = highGear;
    auto groundReference = highGear;
    rules.step(grounded, run, world, sprint);
    rules.step(groundReference, run, world, legacy);
    CHECK(grounded.velocity == groundReference.velocity);
    CHECK(grounded.position == groundReference.position);
    auto jump = run;
    jump.jump = true;
    rules.step(highGear, jump, world, sprint);
    rules.step(ordinary, jump, world, base);
    rules.step(oldSprint, jump, world, legacy);
    REQUIRE_FALSE(highGear.grounded);
    CHECK(ground_speed(highGear) == doctest::Approx(ground_speed(ordinary)));
    CHECK(ground_speed(highGear) < ground_speed(oldSprint));
    CHECK(highGear.velocity.y == ordinary.velocity.y);
    // Continue using ordinary air steering until the contact tick.
    unsigned simulated = 0;
    while (!highGear.grounded && simulated++ < 2 * tick_rate) {
        rules.step(highGear, run, world, sprint);
        rules.step(ordinary, run, world, base);
        CHECK(ground_speed(highGear) == doctest::Approx(ground_speed(ordinary)));
        CHECK(highGear.grounded == ordinary.grounded);
    }
    REQUIRE(highGear.grounded);
    auto reference = highGear;
    rules.step(highGear, run, world, sprint);
    rules.step(reference, run, world, legacy);
    CHECK(highGear.position == reference.position);
    CHECK(highGear.velocity == reference.velocity);
}

TEST_CASE("High Gear removes sprint bonus when grounded movement walks off a ledge")
{
    const auto rules = MovementRules::load(upstreamRules);
    const auto world = flat_world(1);
    const auto melee = rules.weapon_run_speed("melee");
    const auto airCap = melee * rules.document().at("modes").at("air").at("maxSpeed").get<double>();
    MovementModifiers sprint{melee * 1.35};
    sprint.airborneRunSpeedOverride = melee;
    PlayerState player;
    player.grounded = true;
    player.velocity.z = -sprint.weaponRunSpeed;
    MovementInput run{};
    run.forward = 1;
    for (unsigned tick = 0; tick < tick_rate && player.grounded; ++tick)
        rules.step(player, run, world, sprint);
    REQUIRE_FALSE(player.grounded);
    CHECK(ground_speed(player) <= airCap + 1e-9);
}
