#include <doctest/doctest.h>

#include "practice_lineups.hpp"

TEST_CASE("Practice shortcuts respect both binding slots and ignore releases")
{
    const nlohmann::json binds{
        {"practiceFind", {VK_F9, VK_XBUTTON1}},
        {"practiceSave", {0, aimval::wheel_down_key}},
    };
    av::InputSample sample;
    CHECK_FALSE(aimval::practice_shortcut_pressed(binds, "practiceSave", sample));
    sample.edges = {{VK_F9, false, 0}};
    CHECK_FALSE(aimval::practice_shortcut_pressed(binds, "practiceFind", sample));
    sample.edges = {{VK_F9, true, 0}};
    CHECK(aimval::practice_shortcut_pressed(binds, "practiceFind", sample));
    sample.edges = {{VK_XBUTTON1, true, 0}};
    CHECK(aimval::practice_shortcut_pressed(binds, "practiceFind", sample));
    sample.wheel = -1;
    CHECK(aimval::practice_shortcut_pressed(binds, "practiceSave", sample));
    CHECK_FALSE(aimval::practice_shortcut_pressed(binds, "unbound", sample));
}

TEST_CASE("practice_lineups")
{
    using namespace av::sim;
    const auto folder = std::filesystem::path(AV_TEST_SCRATCH) / "practice";
    std::filesystem::create_directories(folder);
    const auto file = folder / "fixture.stand.bin";
    {
        const std::array<std::uint32_t, 2> header{0x31545341, 1};
        const std::array<float, 4> row{0, 0, 0, 0};
        std::ofstream out(file, std::ios::binary);
        out.write(reinterpret_cast<const char*>(header.data()), sizeof header);
        out.write(reinterpret_cast<const char*>(row.data()), sizeof row);
        REQUIRE(static_cast<bool>(out));
    }
    const auto stands = aimval::read_lineup_stands(file);
    REQUIRE(stands.size() == 1);
    CHECK(stands.front() == Vec3{});

    const std::array<Triangle, 2> floor{
        Triangle{{{-100, 0, -100}, {100, 0, 100}, {100, 0, -100}}},
        Triangle{{{-100, 0, -100}, {-100, 0, 100}, {100, 0, 100}}},
    };
    const std::array<ProjectileTriangle, 2> surface{ProjectileTriangle{floor[0], ShotSurface::concrete}, ProjectileTriangle{floor[1], ShotSurface::concrete}};
    const CollisionWorld collision(floor);
    const ProjectileWorld projectiles(surface);
    const Capsule capsule{.3, .9, .25, .65};
    const Vec3 eye{0, 1.75, 0};
    const auto target = incendiary_path(eye, {0, 35 * std::numbers::pi / 180}, projectiles).landing;
    REQUIRE(target);
    const auto found = aimval::find_incendiary_lineup(projectiles, collision, capsule, eye.y, {}, *target, stands, {});
    REQUIRE(found);
    const auto actual = incendiary_path(found->feet + eye, found->view, projectiles).landing;
    REQUIRE(actual);
    CHECK(glm::distance(*actual, *target) < 1.5);

    ThrowPath bounce;
    bounce.points = {{0, 2, 0}, {1, 0, 0}, {1, 0, 0}, {3, 1, 0}};
    bounce.times = {0, .25, .25, 1};
    const auto before = aimval::sample_practice_flight(bounce, .125);
    const auto contact = aimval::sample_practice_flight(bounce, .25);
    const auto after = aimval::sample_practice_flight(bounce, .625);
    REQUIRE(before);
    REQUIRE(contact);
    REQUIRE(after);
    CHECK(before->position.x == doctest::Approx(.5));
    CHECK(contact->position.y == doctest::Approx(0));
    CHECK(contact->direction.y > 0);
    CHECK(after->position.x == doctest::Approx(2));
    CHECK_FALSE(aimval::sample_practice_flight(bounce, 1));

    std::stop_source stop;
    stop.request_stop();
    CHECK_FALSE(aimval::find_incendiary_lineup(projectiles, collision, capsule, eye.y, {}, *target, stands, stop.get_token()));
    std::ofstream(file, std::ios::binary | std::ios::app).put(' ');
    CHECK(aimval::read_lineup_stands(file).empty());
}

TEST_CASE("Practice HUD tool keys yield to assigned actions")
{
    nlohmann::json binds{{"practiceSave", {VK_F8, 0}}, {"practiceFind", {0, VK_F9}}};
    CHECK(aimval::practice_tool_key_available(binds, aimval::practice_landing_key));
    CHECK(aimval::practice_tool_key_available(binds, aimval::practice_hud_key));
    binds["practiceSave"][1] = VK_F10;
    binds["practiceFind"][0] = VK_F7;
    CHECK_FALSE(aimval::practice_tool_key_available(binds, aimval::practice_landing_key));
    CHECK_FALSE(aimval::practice_tool_key_available(binds, aimval::practice_hud_key));
}

TEST_CASE("Shared Practice lineups round-trip for the selected map")
{
    const aimval::PracticePose original{{1, 2, 3}, {1, -.5}, true};
    auto file = aimval::practice_lineup_file("ascent", original);
    const auto round_trip = aimval::read_practice_lineup_file(file, "ascent");
    REQUIRE(round_trip);
    CHECK(round_trip->feet == original.feet);
    CHECK(round_trip->view.yaw == original.view.yaw);
    CHECK(round_trip->view.pitch == original.view.pitch);
    CHECK_FALSE(aimval::read_practice_lineup_file(file, "pitt"));
    file["version"] = 2;
    CHECK_FALSE(aimval::read_practice_lineup_file(file, "ascent"));
    file["version"] = 1;
    file["feet"][0] = "1";
    CHECK_FALSE(aimval::read_practice_lineup_file(file, "ascent"));
    file["feet"][0] = 1001;
    CHECK_FALSE(aimval::read_practice_lineup_file(file, "ascent"));
}
