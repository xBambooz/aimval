#include "../client/drill_session.hpp"
#include "av/core/json.hpp"
#include <doctest/doctest.h>

TEST_CASE("Replay camera uses the recording's standing eye height")
{
    using namespace aimval;
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    const Drill drill{"aimval-arena", "Arena targets", "", "aim", "vandal", "arena.json"};
    const auto doc = av::read_json(root / "data/drills/arena.json");
    auto data = av::read_json(root / "apps/tests/fixtures/openvaim-burst.json");
    data["doc"] = doc;
    const auto burst = av::client::DrillRecording::from_json(data);
    REQUIRE(burst);
    for (const int rules : {0, 2}) {
        DrillLaunchOptions launch;
        auto& origin = launch.workshop.emplace();
        origin.published.item.shareCode = drill.id;
        origin.published.doc = av::sim::parse_scene_doc(doc, drill.file);
        origin.replay = std::make_shared<av::client::DrillRecording>(
            rules == 2 ? *burst : av::client::DrillRecording(burst->seed(), "jett", "upstream"));
        REQUIRE(origin.replay->rules() == rules);
        DrillSession viewer(root, drill, 1, "jett", "upstream", launch);
        CHECK(viewer.camera(103, 1).eye[1] - viewer.render_pose(1).feet.y ==
              doctest::Approx(rules == 2 ? 1.75 : 1.74));
    }
}

TEST_CASE("Replay controls preserve deterministic drill results")
{
    using namespace aimval;
    constexpr auto dt = av::sim::tick_seconds;
    const Drill drill{"aimval-arena", "Arena targets", "", "aim", "vandal", "arena.json"};
    std::optional<DrillSession> viewer(std::in_place, AV_TEST_SOURCE_ROOT, drill, 1, "neon", "upstream");
    av::client::DrillRecording run(static_cast<std::uint32_t>(viewer->drill_file().doc.meta.seed), "neon", "upstream");
    for (unsigned i = 0; i < 512; ++i)
        REQUIRE(run.append(i, av::sim::DrillInput{.fire = i % 64 == 32}));
    REQUIRE(viewer->begin_playback(std::move(run)));
    viewer->advance_playback(32 * dt, true, 1, nullptr);
    CHECK(viewer->round().tick() == 0);
    viewer->advance_playback(32 * dt, false, 1, nullptr);
    CHECK(viewer->round().tick() == 32);
    viewer->advance_playback(32 * dt, false, 2, nullptr);
    CHECK(viewer->round().tick() == 96);
    while (viewer->playback_active()) viewer->advance_playback(dt, false, 1, nullptr);
    const auto tick = viewer->round().tick();
    const auto expected = viewer->result();
    REQUIRE(expected.shots > 0);
    CHECK(viewer->playback_kills().size() == expected.kills);
    DrillSession::seek_playback(viewer, 64, nullptr);
    REQUIRE(viewer->round().tick() == 64);
    av::sim::DrillBodies::Shapes shapes;
    CHECK_FALSE(viewer->bodies().place({}, {}, shapes).empty());
    DrillSession::seek_playback(viewer, tick, nullptr);
    CHECK(viewer->round().tick() == tick);
    CHECK(viewer->result().score == expected.score);
    CHECK(viewer->result().kills == expected.kills);
    CHECK(viewer->result().shots == expected.shots);
    CHECK(viewer->playback_finished());
    CHECK_FALSE(viewer->recording());
    CHECK_FALSE(viewer->presentation().result);
}

TEST_CASE("Workshop replay loads its snapshot without an installed drill")
{
    using namespace aimval;
    const Drill arena{"aimval-arena", "Arena targets", "", "aim", "vandal", "arena.json"};
    auto snapshot = DrillSession(AV_TEST_SOURCE_ROOT, arena, 1, "neon", "upstream").drill_file();
    snapshot.item.shareCode = "ca7ef0373a511ee3";
    snapshot.doc.meta.seed = 4123;
    const Drill catalog_entry{.id = snapshot.item.shareCode,
                              .file = "workshop-" + snapshot.item.shareCode + ".json", .is_creator = true};
    auto recording = std::make_shared<av::client::DrillRecording>(4123, "neon", "upstream");
    REQUIRE(recording->append(0, av::sim::DrillInput{}));
    DrillLaunchOptions launch{.workshop = WorkshopOrigin{
        .published = std::move(snapshot), .code = catalog_entry.id, .ranked = true, .replay = recording}};

    DrillSession viewer(AV_TEST_SOURCE_ROOT, catalog_entry, 1, "neon", "upstream", std::move(launch));
    CHECK(viewer.drill_file().doc.meta.seed == 4123);
    REQUIRE(viewer.begin_playback(std::move(*recording)));
    viewer.advance_playback(av::sim::tick_seconds, false, 1, nullptr);
    CHECK(viewer.playback_finished());
    CHECK_FALSE(viewer.workshop_origin());
}

TEST_CASE("Replay controls apply recorded launch and timed events again after rewind")
{
    using namespace aimval;
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    const Drill drill{"aimval-arena", "Arena targets", "", "aim", "vandal", "arena.json"};
    auto doc = av::read_json(root / "data/drills/arena.json");
    doc["meta"]["seed"] = 73;
    nlohmann::json data{
        {"version", 1}, {"rules", 2}, {"agent", "jett"}, {"ruleset", "upstream"}, {"rank", "gold"},
        {"doc", doc}, {"launch", {{"start", "phantom"}, {"primary", "phantom"}, {"secondary", "classic"}}},
        {"events", {{{"at", 0}, {"kind", "equip"}, {"weapon", "classic"}},
                    {{"at", 1}, {"kind", "buy"}, {"weapon", "vandal"}},
                    {{"at", 2}, {"kind", "armor"}, {"id", "light"}},
                    {{"at", 3}, {"kind", "timer"}, {"paused", true}},
                    {{"at", 7}, {"kind", "timer"}, {"paused", false}}}},
        {"result", {{"ticks", 8}, {"kills", 0}, {"hits", 0}, {"shots", 0}, {"headshots", 0},
                    {"time", .0625}, {"score", 99}, {"endReason", "time"}}}};
    for (int i = 0; i < 8; ++i) data["inputs"].push_back({0, 0, 0, 0, 0, nullptr, 3});
    auto run = av::client::DrillRecording::from_json(data);
    REQUIRE(run);
    DrillLaunchOptions launch;
    auto& origin = launch.workshop.emplace();
    origin.published.item.shareCode = drill.id;
    origin.published.doc = av::sim::parse_scene_doc(doc, drill.file);
    origin.replay = std::make_shared<av::client::DrillRecording>(*run);
    launch.apply_replay(*run);
    CHECK(launch.rank_id == "gold");
    std::optional<DrillSession> viewer(std::in_place, root, drill, 1, "jett", "upstream", launch);
    REQUIRE(viewer->begin_playback(std::move(*run)));
    CHECK(viewer->active_weapon() == "phantom");
    for (int pass = 0; pass < 2; ++pass) {
        DrillSession::seek_playback(viewer, 1, nullptr);
        CHECK(viewer->active_weapon() == "classic");
        DrillSession::seek_playback(viewer, 8, nullptr);
        CHECK(viewer->active_weapon() == "vandal");
        CHECK(viewer->round().armor_max() == 25);
        CHECK(viewer->round().paused_seconds() == 4 * av::sim::tick_seconds);
        CHECK(viewer->result().score != 99);
    }
}
