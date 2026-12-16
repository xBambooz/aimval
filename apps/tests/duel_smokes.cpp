#include "av/core/json.hpp"
#include "av/net/duels.hpp"
#include "av/net/map_assets.hpp"
#include "av/net/snapshots.hpp"

#include <doctest/doctest.h>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <string>
#include <vector>

using namespace av;

namespace {

const std::filesystem::path rulesets = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";

nlohmann::json scene_doc(nlohmann::json smokes)
{
    nlohmann::json scene = {
        {"id", "smoky"}, {"freezeSeconds", 4}, {"timeLimit", 100},
        {"sides", {{"attacker", {{"spawn", {{"area", {{0, 0, 5}, {0, 0, 5}}}, {"yaw", {0, 0}}}}}},
                   {"defender", {{"spawn", {{"area", {{0, 0, -5}, {0, 0, -5}}}, {"yaw", {0, 0}}}}}}}}};
    if (!smokes.is_null()) scene["smokes"] = std::move(smokes);
    return {{"map", "ascent"}, {"revision", 1u}, {"setups", {scene}}};
}

struct Floor {
    std::array<sim::Triangle, 2> triangles{{
        {{{-30, 0, -30}, {-30, 0, 30}, {30, 0, -30}}},
        {{{-30, 0, 30}, {30, 0, 30}, {30, 0, -30}}}}};
    sim::CollisionWorld world{triangles};
    sim::MovementRules rules = net::network_movement_rules();
};

} // namespace

TEST_CASE("Scene smokes parse with defaults and reject bad entries")
{
    const auto parse = [](nlohmann::json smokes) {
        return net::parse_duel_setups(scene_doc(std::move(smokes)), "ascent");
    };
    CHECK(parse(nullptr).front().smokes.empty());
    const auto setups = parse({{{"agent", "omen"}, {"x", 1}, {"y", 0.5}, {"z", -2}},
                               {{"agent", "clove"}, {"x", 3}, {"y", 0}, {"z", 4}, {"delay", 2.5}}});
    REQUIRE(setups.front().smokes.size() == 2);
    CHECK(setups.front().smokes[0].agent == *net::smoke_agent_index("omen"));
    CHECK(setups.front().smokes[0].delay == 0);
    CHECK(setups.front().smokes[0].position == sim::Vec3(1, 0.5, -2));
    CHECK(setups.front().smokes[1].delay == doctest::Approx(2.5));
    CHECK_THROWS(parse({{{"agent", "sova"}, {"x", 0}, {"y", 0}, {"z", 0}}}));
    CHECK_THROWS(parse({{{"agent", "omen"}, {"x", 0}, {"y", 0}, {"z", 0}, {"delay", -1}}}));
    CHECK_THROWS(parse({{{"agent", "omen"}, {"x", 0}, {"y", 0}, {"z", 0}, {"delay", 9999}}}));
    CHECK_THROWS(parse({{{"agent", "omen"}, {"y", 0}, {"z", 0}}}));
    nlohmann::json many = nlohmann::json::array();
    for (std::size_t i = 0; i <= net::maxSceneSmokes; ++i) {
        many.push_back({{"agent", "jett"}, {"x", 0}, {"y", 0}, {"z", 0}});
    }
    CHECK_THROWS(parse(many));
    many.erase(many.begin());
    CHECK(parse(many).front().smokes.size() == net::maxSceneSmokes);
}

TEST_CASE("Server validation keeps smokes over the map and drops the scene otherwise")
{
    Floor floor;
    const auto check = [&](nlohmann::json smokes) {
        std::vector<std::string> invalid;
        const auto list = net::validate_duel_list(scene_doc(std::move(smokes)), "ascent",
            net::MovementMap{floor.world, {}}, floor.rules,
            [&](std::string_view id, std::string_view why) {
                invalid.push_back(std::string(id) + ": " + std::string(why));
            });
        return std::pair{list.scenes.size(), invalid};
    };
    CHECK(check({{{"agent", "omen"}, {"x", 0}, {"y", 1}, {"z", 0}}}).first == 1);
    const auto off = check({{{"agent", "omen"}, {"x", 500}, {"y", 1}, {"z", 0}}});
    CHECK(off.first == 0);
    REQUIRE(off.second.size() == 1);
    CHECK(off.second[0].find("outside the map") != std::string::npos);
    const auto high = check({{{"agent", "clove"}, {"x", 0}, {"y", 40}, {"z", 0}}});
    CHECK(high.first == 0);
}

TEST_CASE("Smoke table matches the game data and the wire ids")
{
    const auto table = net::SmokeTable::load(rulesets / "smokes.json");
    for (std::size_t i = 0; i < net::smokeAgents.size(); ++i) {
        CAPTURE(net::smokeAgents[i]);
        REQUIRE(table.find(static_cast<std::uint8_t>(i)));
    }
    const auto& omen = *table.find(*net::smoke_agent_index("omen"));
    CHECK(omen.radius == doctest::Approx(4.1));
    CHECK(omen.duration == doctest::Approx(14.7));
    const auto& clove = *table.find(*net::smoke_agent_index("clove"));
    CHECK(clove.duration == doctest::Approx(13.5));
    const auto doc = read_json(rulesets / "smokes.json");
    for (const auto& [id, row] : doc.at("agents").items()) {
        CAPTURE(id);
        CHECK(net::smoke_agent_index(id));
        CHECK_FALSE(row.at("source").get<std::string>().empty());
    }
}

TEST_CASE("Smoke phases follow the table and only a holding smoke blocks sight")
{
    const auto table = net::SmokeTable::load(rulesets / "smokes.json");
    const auto& omen = *table.find(*net::smoke_agent_index("omen"));
    const net::Tick form = 1000;
    const auto expand = net::smoke_ticks(omen.expand);
    const auto end = form + net::smoke_ticks(omen.duration);
    CHECK(net::smoke_ticks(omen.duration) == 1882);
    CHECK(net::smoke_phase(omen, form, form - 1) == net::SmokePhase::pending);
    CHECK(net::smoke_phase(omen, form, form) == net::SmokePhase::forming);
    CHECK(net::smoke_phase(omen, form, form + expand) == net::SmokePhase::holding);
    CHECK(net::smoke_phase(omen, form, end - 1) == net::SmokePhase::holding);
    CHECK(net::smoke_phase(omen, form, end) == net::SmokePhase::dispersing);
    CHECK(net::smoke_phase(omen, form, end + net::smoke_ticks(omen.contract))
          == net::SmokePhase::gone);
    CHECK_FALSE(net::smoke_blocks_sight(omen, form, form));
    CHECK(net::smoke_blocks_sight(omen, form, form + expand));
    CHECK_FALSE(net::smoke_blocks_sight(omen, form, end));
}

TEST_CASE("A formed smoke occludes the visibility ray and the sight check")
{
    const auto rules = net::network_movement_rules();
    const auto table = net::SmokeTable::load(rulesets / "smokes.json");
    sim::PlayerState viewer{{0, 0, 0}, {}, {0, 0}, 0, true};
    sim::PlayerState target{{0, 0, -10}, {}, {std::numbers::pi, 0}, 0, true};
    CHECK(net::duel_can_see(nullptr, rules, viewer, target));

    const std::vector<net::SmokeInstance> smokes{
        {*net::smoke_agent_index("omen"), {0, 1, -5}, 1000}};
    const net::Tick expand = net::smoke_ticks(table.find(smokes[0].agent)->expand);
    // Still forming: no occlusion.
    auto spheres = net::active_smokes(smokes, table, 1000 + expand - 1);
    CHECK(spheres.empty());
    CHECK(net::duel_can_see(nullptr, rules, viewer, target, net::defaultSightConfig, spheres));
    // Holding: the ray from the eye to every sample point passes through the sphere.
    spheres = net::active_smokes(smokes, table, 1000 + expand);
    REQUIRE(spheres.size() == 1);
    CHECK_FALSE(net::duel_can_see(nullptr, rules, viewer, target, net::defaultSightConfig,
                                  spheres));
    // A smoke off to the side does not block.
    const std::vector<net::SmokeInstance> aside{
        {*net::smoke_agent_index("omen"), {9, 1, -5}, 1000}};
    CHECK(net::duel_can_see(nullptr, rules, viewer, target, net::defaultSightConfig,
                            net::active_smokes(aside, table, 1000 + expand)));
    // After its duration the smoke is gone.
    const auto end = 1000 + net::smoke_ticks(table.find(smokes[0].agent)->duration);
    CHECK(net::duel_can_see(nullptr, rules, viewer, target, net::defaultSightConfig,
                            net::active_smokes(smokes, table, end)));
    // A viewer standing inside a smoke sees nothing.
    const std::vector<net::SmokeInstance> inside{
        {*net::smoke_agent_index("omen"), {0, 1, 0}, 1000}};
    CHECK_FALSE(net::duel_can_see(nullptr, rules, viewer, target, net::defaultSightConfig,
                                  net::active_smokes(inside, table, 1000 + expand)));
}

TEST_CASE("The pulled Haven draft carries dashboard spawns and smokes")
{
    const auto setups = net::load_duel_setups(
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels", "triad", true);
    REQUIRE(setups.size() >= 40);
    std::size_t withSmokes = 0;
    for (const auto& setup : setups) {
        if (!setup.smokes.empty()) ++withSmokes;
    }
    CHECK(withSmokes >= 20);
    const auto& scene = *std::ranges::find_if(setups, [](const auto& setup) {
        return setup.id == "luna-triad-c-garage-vs-c-side-path";
    });
    REQUIRE(scene.smokes.size() == 1);
    CHECK(scene.smokes[0].agent == *net::smoke_agent_index("clove"));
    CHECK(scene.smokes[0].position.x == doctest::Approx(-106.89528785810032).epsilon(1e-6));
    CHECK(scene.smokes[0].position.y == doctest::Approx(4.0));
    CHECK(scene.smokes[0].position.z == doctest::Approx(8.061321964525078).epsilon(1e-6));
}

TEST_CASE("The duel room arms scene smokes at round start and snapshots carry them")
{
    Floor floor;
    auto rules = std::make_shared<net::DuelRules>(rulesets);
    auto map = std::make_shared<net::MovementMap>(net::MovementMap{floor.world, {}});
    auto lists = std::make_shared<net::DuelSceneLists>();
    const sim::Vec3 a(0, 0, 5), b(0, 0, -5);
    net::DuelSetup scene{"smoky", {{{a, a, 0, 0, a}, {b, b, std::numbers::pi, std::numbers::pi, b}}},
                         4, 400, 1};
    scene.smokes = {{*net::smoke_agent_index("omen"), {0, 1, 0}, 0},
                    {*net::smoke_agent_index("clove"), {2, 1, 0}, 2.0}};
    REQUIRE(lists->publish(std::make_shared<net::DuelSceneList>(
        net::DuelSceneList{1, {scene}})));
    auto room = net::make_duel_simulation({map, lists}, floor.rules, rules, 27, "vandal", {}, {}, 0);
    std::array<net::PlayerMove, 2> moves{{{1, {}}, {2, {}}}};
    (void)room->step(10, moves);
    const auto state = *room->duel_state();
    REQUIRE(state.smokes.size() == 2);
    // Delay 0 starts forming at round start (tick 10).
    CHECK(state.smokes[0].form == 10);
    CHECK(state.smokes[1].form == 10 + 2 * net::tickRate);
    CHECK(state.smokes[0].position == std::array<std::int32_t, 3>{0, 1000, 0});

    // The wire round trip keeps them.
    net::Snapshot snapshot;
    snapshot.tick = 10;
    snapshot.duel = state;
    net::SnapshotHistory history;
    const auto encoded = net::encode_snapshot(snapshot, 0, history, 0, {});
    net::Reader reader(encoded);
    const auto decoded = net::decode_snapshot(reader, history);
    REQUIRE(decoded);
    REQUIRE(decoded->duel);
    CHECK(decoded->duel->smokes == state.smokes);
}
