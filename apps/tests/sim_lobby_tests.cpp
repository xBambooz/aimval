#include <doctest/doctest.h>

#include "av/core/json.hpp"
#include "av/sim/drill_history.hpp"
#include "av/sim/drill_round.hpp"
#include "av/sim/lobby_data.hpp"
#include "../../game/screens/lobby_motion.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path lobby_scratch(const char* name)
{
    const fs::path dir = fs::path(AV_TEST_SCRATCH) / "lobby" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

} // namespace

TEST_CASE("Lobby launch picker opens only on the first normal load")
{
    CHECK(av::sim::lobby_launch_picker(true, ""));
    CHECK_FALSE(av::sim::lobby_launch_picker(false, ""));
    for (const auto* view : {"lobby", "lobby-picker", "lobby-stats", "lobby-board", "playlists", "playlist-edit"}) {
        CHECK_FALSE(av::sim::lobby_launch_picker(true, view));
    }
}

TEST_CASE("Hours played enforces 1800s cap, excludes incomplete runs, and seeds from DrillHistory")
{
    const fs::path dir = lobby_scratch("hours-played");
    av::sim::DrillHistory history(dir);

    av::sim::DrillResult r1;
    r1.complete = true;
    r1.score = 1200;
    r1.time = 45.0;
    r1.rank = "gold";
    history.append("drill-a", r1);

    av::sim::DrillResult r2;
    r2.complete = true;
    r2.score = 900;
    r2.time = 2400.0; // Exceeds 1800s cap -> should clamp to 1800s
    r2.rank = "gold";
    history.append("drill-b", r2);

    const fs::path hours_file = dir / "hours-played.json";
    CHECK(av::sim::load_or_seed_hours_played(hours_file, nullptr).total == 0);
    CHECK_FALSE(fs::exists(hours_file));
    auto hours = av::sim::load_or_seed_hours_played(hours_file, &history);
    CHECK(hours.total == doctest::Approx(1845.0));
    CHECK(hours.codes.at("drill-a") == doctest::Approx(45.0));
    CHECK(hours.codes.at("drill-b") == doctest::Approx(1800.0));
    CHECK(hours.lastRunId > 0);

    // Incomplete round (quit early) is NOT counted.
    av::sim::add_round_hours(hours, "drill-a", 120.0, "2026-12-06", false, 999);
    CHECK(hours.total == doctest::Approx(1845.0));

    // Duplicate runId is NOT counted twice.
    av::sim::add_round_hours(hours, "drill-a", 60.0, "2026-12-06", true, hours.lastRunId);
    CHECK(hours.total == doctest::Approx(1845.0));

    // Completed new round updates total, day map, and per-code totals, and persists cleanly.
    av::sim::add_round_hours(hours, "drill-a", 155.0, "2026-12-06", true, hours.lastRunId + 1);
    CHECK(hours.total == doctest::Approx(2000.0));
    CHECK(hours.codes.at("drill-a") == doctest::Approx(200.0));
    CHECK(hours.days.at("2026-12-06") >= 155.0);

    av::sim::save_hours_played(hours_file, hours);
    const auto reloaded = av::sim::load_or_seed_hours_played(hours_file, nullptr);
    CHECK(reloaded.total == doctest::Approx(2000.0));
    CHECK(reloaded.codes.at("drill-a") == doctest::Approx(200.0));

    CHECK(av::sim::format_hours_played(30.0) == "<1 min");
    CHECK(av::sim::format_hours_played(900.0) == "15 min");
    CHECK(av::sim::format_hours_played(5400.0) == "1.5 h");
}

TEST_CASE("Lobby restores valid preferences alongside mistyped or out-of-range values")
{
    using namespace av::sim;
    const auto dir = lobby_scratch("partial-settings");
    const auto file = dir / "preferences.json";
    std::ofstream(file) << R"({"map":"Ascent","only":null,"sort":42,"type":{},"sel":false})";
    const auto picks = load_lobby_picks(file);
    CHECK(picks.map == "Ascent");
    CHECK(picks.sort == "rec");
    CHECK(picks.only.empty());
    CHECK(picks.type.empty());
    CHECK(picks.sel.empty());
    std::ofstream(file) << R"({"d":{"seconds":4294967356,"heads":true,"trBots":4,"trMove":"smooth"}})";
    const auto tweaks = load_drill_tweaks(file);
    REQUIRE(tweaks.contains("d"));
    CHECK(tweaks.at("d").seconds == 0);
    CHECK(tweaks.at("d").heads);
    CHECK(tweaks.at("d").trBots.empty());
    CHECK(tweaks.at("d").trMove == "smooth");
    std::ofstream(file) << R"({"a17a005000000110":{"mirror":true,"bots":3.5}})";
    const auto rush = load_aim_rush_picks(file);
    REQUIRE(rush.contains("a17a005000000110"));
    CHECK(rush.at("a17a005000000110").mirror);
    CHECK(rush.at("a17a005000000110").bots == 5);
    std::ofstream(file) << R"({"total":124.5,"lastRunId":"legacy"})";
    const auto hours = load_or_seed_hours_played(file, nullptr);
    CHECK(hours.total == 124.5);
    CHECK(hours.lastRunId == 0);
    std::ofstream(file) << R"({"v":null,"projects":{}})";
    CHECK(load_drill_loadouts(file).empty());
}

TEST_CASE("Lobby never removes a destination when atomic replacement fails")
{
    const auto dir = lobby_scratch("replace-error");
    const auto destination = dir / "occupied.json";
    fs::create_directory(destination);
    CHECK_THROWS(av::sim::save_lobby_picks(destination, {}));
    CHECK(fs::is_directory(destination));
    CHECK_FALSE(fs::exists(dir / "occupied.json.tmp"));
}

TEST_CASE("Drill tweaks round trip storage and apply cleanly to SceneDoc")
{
    const fs::path dir = lobby_scratch("tweaks");
    const fs::path file = dir / "drill-tweaks.json";

    av::sim::DrillTweaksMap initial;
    av::sim::DrillTweaks tw;
    tw.seconds = 120;
    tw.heads = true;
    tw.trSpeed = "fast";
    tw.trDist = "far";
    tw.trMove = "erratic";
    tw.trBots = "2";
    initial["a17a005000000110"] = tw;
    initial["noop-code"] = av::sim::DrillTweaks{};

    av::sim::save_drill_tweaks(file, initial);
    const auto loaded = av::sim::load_drill_tweaks(file);
    REQUIRE(loaded.contains("a17a005000000110"));
    CHECK_FALSE(loaded.contains("noop-code"));
    CHECK(loaded.at("a17a005000000110") == tw);

    av::sim::DrillFile drill;
    drill.item.name = "Aim Rush - Layout 1";
    drill.doc.rules.duration = 60.0;
    av::sim::SceneBlock smoke;
    smoke.id = "smoke-1";
    smoke.surface = "smoke";
    smoke.extras = {{"leaveAfter", 60.0}};
    drill.doc.blocks.push_back(smoke);
    av::sim::apply_drill_tweaks(drill, tw);
    CHECK(drill.doc.rules.duration == doctest::Approx(120.0));
    CHECK(drill.doc.rules.extras.at("headshotOnly") == true);

    CHECK(av::sim::heads_allowed(drill.doc, "Aim Rush - Layout 1"));
    CHECK(av::sim::heads_allowed(drill.doc, "Aim Reflex Rush"));
    CHECK_FALSE(av::sim::heads_allowed(drill.doc, "Ascent A Main"));
}

TEST_CASE("Lobby scores Aim Rush by points and moments by completed times only")
{
    using namespace av::sim;
    std::vector<LobbyDrillEntry> entries(3);
    entries[0].code = "a17a005000000110";
    entries[0].type = "hold";
    entries[0].fullName = "Aim Rush - Layout 1";
    entries[1].code = "d91e59534def4218";
    entries[1].type = "moment";
    entries[1].fullName = "Ascent HOLD A SITE";
    entries[2].code = "custom";
    entries[2].type = "aim";
    entries[2].fullName = "Clear The Site";

    const std::vector<DrillHistory::RunSummary> runs{
        {1, entries[0].code, "gold", 320, 150, "", "died"},
        {2, entries[0].code, "gold", 220, 50, "", "time"},
        {3, entries[1].code, "gold", 200, 12, "", "cleared"},
        {4, entries[1].code, "gold", 300, 16, "", "cleared"},
        {5, entries[1].code, "gold", 500, 1, "", "died"},
        {6, entries[1].code, "gold", 600, 2, "", "time"},
        {7, entries[2].code, "gold", 0, 20, "", "time"},
        {8, entries[1].code, "gold", 0, std::numeric_limits<double>::infinity(), "", "cleared"},
        {9, "removed", "gold", 900, 1, "", "cleared"}
    };
    apply_lobby_history(entries, runs);
    CHECK_FALSE(entries[0].timeBased);
    CHECK(entries[0].bestScore == 320);
    CHECK(entries[1].timeBased);
    CHECK(entries[1].bestTime == 12);
    CHECK(entries[1].lastRunId == 8);
    CHECK(entries[1].lastRunPosition == 8);
    CHECK_FALSE(entries[2].timeBased);
    CHECK(entries[2].bestScore == 0);
    const auto recent = recent_lobby_runs(entries[1], runs);
    REQUIRE(recent.size() == 2);
    CHECK(recent.front().id == 3);
    CHECK(recent.back().id == 4);
    const auto last = recent_lobby_runs(entries[1], runs, 1);
    REQUIRE(last.size() == 1);
    CHECK(last.front().id == 4);
    CHECK(recent_lobby_runs(entries[1], runs, 0).empty());

    apply_lobby_history(entries, {runs[4]});
    CHECK_FALSE(entries[1].bestTime);
    CHECK(entries[1].lastRunId == 5);
    CHECK(entries[1].lastRunPosition == 1);
    CHECK(entries[0].lastRunPosition == 0);
    CHECK_FALSE(entries[0].bestScore);
}

TEST_CASE("Home orders drills by their latest occurrence including failed and imported runs")
{
    using namespace av::sim;
    std::vector<LobbyDrillEntry> entries(3);
    entries[0].code = "a";
    entries[0].type = "moment";
    entries[1].code = "b";
    entries[2].code = "unused";
    apply_lobby_history(entries, {{0, "a"}, {0, "removed"}, {0, "b"}, {0, "a"}});
    CHECK(entries[0].lastRunPosition == 4);
    CHECK_FALSE(entries[0].bestTime);
    CHECK(entries[1].lastRunPosition == 3);
    CHECK(entries[2].lastRunPosition == 0);
    apply_lobby_history(entries, {});
    CHECK(entries[0].lastRunPosition == 0);
    CHECK(entries[1].lastRunPosition == 0);
}

TEST_CASE("Lobby merges imported history without changing native runs")
{
    using namespace av::sim;
    const auto file = lobby_scratch("import-history") / "history.json";
    const std::vector<DrillHistory::RunSummary> native{
        {1, "timed", "gold", 50, 20, "2024-01-01 00:00:00", "cleared"},
        {2, "timed", "gold", 60, 15, "2024-01-03 00:00:00", "cleared"}};
    auto display = native;
    merge_openvaim_history(display, file.parent_path() / "missing.json");
    REQUIRE(display.size() == 2);
    CHECK(display[0].id == native[0].id);
    CHECK(display[1].playedAt == native[1].playedAt);
    std::ofstream(file) << "not json";
    merge_openvaim_history(display, file);
    REQUIRE(display.size() == 2);
    CHECK(display[1].id == native[1].id);
    CHECK(display[0].score == native[0].score);
    std::ofstream(file) << R"([
        {"record":{"shareCode":"timed","createdAt":1704153600900,"score":110,"seconds":11,"end":"cleared"}},
        {"record":{"shareCode":"timed","createdAt":1704153600100,"score":100,"seconds":12,"end":"cleared"}},
        {"origin":"local","record":{"shareCode":"timed","createdAt":1704326400000,"score":200,"seconds":1,"end":"died"}},
        {"origin":"local","record":{"shareCode":"timed","createdAt":1704412800000,"score":300,"seconds":2,"end":"cleared","deletedAt":1704500000000}},
        {"record":{"shareCode":"timed-other","createdAt":1704412800000,"score":400,"seconds":3,"end":"cleared"}},
        {"record":{"shareCode":"timed","createdAt":"bad","score":1,"seconds":1,"end":"cleared"}},
        {"record":{"shareCode":"timed","createdAt":253402300800000,"score":1,"seconds":1,"end":"cleared"}},
        {"record":{"shareCode":"timed","createdAt":-62135596800001,"score":1,"seconds":1,"end":"cleared"}}
    ])";
    merge_openvaim_history(display, file);
    REQUIRE(display.size() == 6);
    CHECK(std::count_if(display.begin(), display.end(), [](const auto& run) { return run.score == 200; }) == 1);
    CHECK(std::count_if(display.begin(), display.end(), [](const auto& run) { return run.score == 300; }) == 0);
    LobbyDrillEntry entry;
    entry.code = "timed";
    entry.type = "moment";
    entry.timeBased = true;
    const auto runs = recent_lobby_runs(entry, display);
    REQUIRE(runs.size() == 4);
    CHECK(runs[0].score == 50);
    CHECK(runs[1].score == 100);
    CHECK(runs[1].time == 12);
    CHECK(runs[1].rank.empty());
    CHECK(runs[1].playedAt == "2024-01-02 00:00:00");
    CHECK(runs[2].score == 110);
    CHECK(runs[3].score == 60);
    std::vector<LobbyDrillEntry> entries{entry};
    apply_lobby_history(entries, display);
    REQUIRE(entries[0].bestTime);
    CHECK(*entries[0].bestTime == 11);
    CHECK(native.size() == 2);
    CHECK(native[0].playedAt == "2024-01-01 00:00:00");
    fs::remove(file);
}

TEST_CASE("Lobby refresh merges current local runs and detects same-size history edits")
{
    using namespace av::sim;
    const auto file = lobby_scratch("refresh-history") / "history.json";
    const auto write = [&](int score) {
        std::ofstream(file) << R"([{"record":{"shareCode":"import","createdAt":0,"seconds":1,"end":"time","score":)"
                            << score << "}}]";
    };
    write(42);
    const auto stamp = fs::last_write_time(file);
    std::vector<DrillHistory::RunSummary> rows;
    merge_openvaim_history(rows, file);
    REQUIRE(rows.size() == 1);
    rows.front().score = 0;
    rows = {{9, "later", "", 1, 1, "1970-01-02 00:00:00", "time"},
            {10, "tie", "", 1, 1, "1970-01-01 00:00:00", "time"}};
    merge_openvaim_history(rows, file);
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].drill == "tie");
    CHECK(rows[1].score == 42);
    CHECK(rows[1].id == 2);
    CHECK(rows[2].drill == "later");
    write(43);
    fs::last_write_time(file, stamp);
    rows.clear();
    merge_openvaim_history(rows, file);
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().score == 43);
    fs::remove(file);
    rows.clear();
    merge_openvaim_history(rows, file);
    CHECK(rows.empty());
}

TEST_CASE("Lobby titles keep their storage when stripping type labels and pre-aim suffixes")
{
    av::sim::LobbyDrillEntry a, b;
    a.code = "a";
    a.fullName = "Ascent - Long route through the courtyard, Angle holding";
    a.typeLabel = "Angle holding";
    b.code = "b";
    b.fullName = "Mid pre-aim (left)";
    const auto groups = av::sim::build_lobby_groups({a, b}, {});
    REQUIRE(groups.size() == 2);
    CHECK(groups.front().name == "Long route through the courtyard");
    CHECK(groups.back().name == "Mid (left)");
}

TEST_CASE("Lobby grouping, filtering per tab, and map picker ordering match openVaim")
{
    std::vector<av::sim::LobbyDrillEntry> entries;
    {
        av::sim::LobbyDrillEntry e1;
        e1.code = "ascent-easy";
        e1.fullName = "Easy-Ascent A Main";
        e1.name = av::sim::normalize_lobby_title(e1.fullName);
        e1.mapId = "ascent";
        e1.mapLabel = "Ascent";
        e1.mapKey = "ascent";
        e1.type = "aim";
        e1.typeLabel = "Pre-aim";
        e1.playCount = 100;
        e1.sortOrder = 2;
        e1.difficultyLevel = 1;
        e1.difficultyLabel = "Easy";
        entries.push_back(e1);

        av::sim::LobbyDrillEntry e2 = e1;
        e2.code = "ascent-hard";
        e2.fullName = "Hard-Ascent A Main";
        e2.difficultyLevel = 3;
        e2.difficultyLabel = "Hard";
        entries.push_back(e2);

        av::sim::LobbyDrillEntry e3;
        e3.code = "bonsai-hold";
        e3.fullName = "Split B Hold";
        e3.name = e3.fullName;
        e3.mapId = "bonsai";
        e3.mapLabel = "Split";
        e3.mapKey = "bonsai";
        e3.type = "hold";
        e3.typeLabel = "Angle holding";
        e3.playCount = 500;
        e3.sortOrder = 1;
        e3.fav = true;
        entries.push_back(e3);
    }

    std::map<std::string, av::sim::LobbyDrillEntry> by_code;
    for (const auto& e : entries) by_code.emplace(e.code, e);

    const auto groups = av::sim::build_lobby_groups(entries, {});
    REQUIRE(groups.size() == 2);
    CHECK(groups[0].versions.size() == 2);
    CHECK(groups[0].versions[0].label == "Easy");
    CHECK(groups[0].versions[1].label == "Hard");

    const auto& key = groups[0].key;
    const auto switched = av::sim::build_lobby_groups(entries, {{key, "ascent-hard"}});
    REQUIRE(switched.size() == 2);
    REQUIRE(switched[0].code == "ascent-hard");
    std::vector<std::string> favorites{"bonsai-hold", "ascent-easy"};
    av::sim::toggle_lobby_favorite(switched[0], favorites);
    CHECK(favorites == std::vector<std::string>{"bonsai-hold"});
    av::sim::toggle_lobby_favorite(switched[0], favorites);
    CHECK(favorites == std::vector<std::string>{"bonsai-hold", "ascent-hard"});
    favorites.push_back("ascent-easy");
    av::sim::toggle_lobby_favorite(switched[0], favorites);
    CHECK(favorites == std::vector<std::string>{"bonsai-hold"});

    const auto ascent_tabs = av::sim::lobby_tabs_for_map(groups, by_code, "Ascent");
    REQUIRE(ascent_tabs.size() == 1);
    CHECK(ascent_tabs[0] == "Pre-aim");

    const auto all_tabs = av::sim::lobby_tabs_for_map(groups, by_code, "");
    REQUIRE(all_tabs.size() == 2);

    const auto only_hold = av::sim::filter_and_sort_groups(groups, by_code, "", "Angle holding", "", "rec", "");
    REQUIRE(only_hold.size() == 1);
    CHECK(only_hold[0]->code == "bonsai-hold");

    const auto only_fav = av::sim::filter_and_sort_groups(groups, by_code, "", "", "fav", "rec", "");
    REQUIRE(only_fav.size() == 1);
    CHECK(only_fav[0]->code == "bonsai-hold");

    // A pending keystroke can change the results before the next frame is drawn.
    const auto both = av::sim::filter_and_sort_groups(groups, by_code, "", "", "", "rec", "");
    REQUIRE(both.size() == 2);
    CHECK(av::sim::lobby_selection(both, both[0]->key, 1) == both[1]);
    CHECK(av::sim::lobby_selection(both, both[1]->key, 1) == both[1]);
    CHECK(av::sim::lobby_selection(both, both[1]->key, -1) == both[0]);
    CHECK(av::sim::lobby_selection(both, both[0]->key, -1) == both[0]);
    CHECK(av::sim::lobby_selection(both, "deleted", 1) == both[0]);
    CHECK(av::sim::lobby_selection(only_fav, key) == only_fav[0]);
    const auto none = av::sim::filter_and_sort_groups(groups, by_code, "", "", "", "rec", "no such drill");
    CHECK(av::sim::lobby_selection(none, key) == nullptr);
    CHECK(av::sim::lobby_selection(none, key, 1) == nullptr);

    const auto picker = av::sim::build_lobby_map_picker(groups, by_code, true, 3);
    REQUIRE(picker.size() == 5);
    CHECK(picker[0].id == "all");
    CHECK(picker[1].id == "ascent");
    CHECK(picker[2].id == "bonsai");
    CHECK(picker[3].id == "playlists");
    CHECK(picker[3].count == 3);
    CHECK(picker[4].isCreate);
}

TEST_CASE("Aim Rush picks, start weapon toggle, and DrillPlan builder")
{
    av::sim::DrillFile aim_rush;
    aim_rush.item.shareCode = "a17a005000000110";
    aim_rush.doc.rules.duration = 60.0;
    aim_rush.doc.playerSpawn = {{1.5, 0.0, 4.0}, 0.4};

    av::sim::SceneActor actor0;
    actor0.id = "actor-1";
    actor0.name = "Bot 1";
    av::sim::ReplayBehavior replay;
    replay.live = 2;
    actor0.behaviors.push_back(av::sim::Behavior{av::sim::BehaviorKind::replay, replay});
    aim_rush.doc.actors.push_back(actor0);

    aim_rush.doc.extras["dispatchers"] = nlohmann::json::array({
        {{"id", "dispatcher-1"}, {"routes", nlohmann::json::array({{{"templateId", "actor-1"}}})}}
    });
    aim_rush.doc.extras["waves"] = {
        {"plans", nlohmann::json::array({
            {{"bots", nlohmann::json::array({{{"d", "dispatcher-1"}, {"at", 0.0}}})}}
        })}
    };

    av::sim::apply_aim_rush_picks(aim_rush, av::sim::AimRushPick{.bots = 3, .mirror = true});
    CHECK(aim_rush.doc.actors.size() == 3);
    CHECK(aim_rush.doc.extras["dispatchers"].size() == 3);
    CHECK(aim_rush.doc.extras["waves"]["plans"][0]["bots"].size() == 3);
    const auto* r0 = aim_rush.doc.actors[0].behaviors[0].as<av::sim::ReplayBehavior>();
    REQUIRE(r0);
    CHECK(r0->extras.value("mimic", 0) == 1);

    av::sim::SceneSpawner sp;
    sp.id = "sp_0";
    sp.kind = av::sim::SpawnerKind::fixed;
    sp.actorTemplateId = "actor-1";
    sp.position = {0.0, 0.0, -5.0};
    aim_rush.doc.spawners.push_back(sp);

    const auto plan = av::sim::build_drill_plan(aim_rush.doc);
    CHECK(plan.count >= 1);
    REQUIRE(plan.starts.size() == 1);
    CHECK(plan.starts[0].x == doctest::Approx(1.5));

    av::sim::DrillLoadoutPick pick;
    pick = av::sim::toggle_start_gun("vandal", pick, "phantom");
    pick = av::sim::toggle_start_gun("vandal", pick, "sheriff");
    const auto guns = av::sim::resolve_start_guns("vandal", pick);
    REQUIRE(guns.main.has_value());
    CHECK(*guns.main == "phantom");
    CHECK(guns.side == "sheriff");
    CHECK(guns.first == "phantom");
    pick = av::sim::toggle_start_gun("vandal", pick, "reset");
    CHECK(pick == av::sim::DrillLoadoutPick{});
}

TEST_CASE("Lobby picker motion reverses cleanly and drops stale completions")
{
    using namespace aimval::lobby_motion;
    CHECK(wipe_ease(0.0) == doctest::Approx(0.0));
    CHECK(wipe_ease(1.0) == doctest::Approx(1.0));
    double previous = -1.0;
    for (int i = 0; i <= 10; ++i) {
        const double value = wipe_ease(i / 10.0);
        CHECK(value >= previous);
        previous = value;
    }

    // A reversal starts from the displayed value, not from the start or the target.
    Eased timer;
    timer.retarget(0.0, 1.0, picker_wipe, wipe_ease);
    const double shown = timer.value(0.20, wipe_ease);
    CHECK(shown > 0.0);
    CHECK(shown < 1.0);
    timer.retarget(0.20, 0.0, picker_wipe, wipe_ease);
    CHECK(timer.value(0.20, wipe_ease) == doctest::Approx(shown));
    CHECK(timer.value(0.20 + picker_wipe, wipe_ease) == doctest::Approx(0.0));

    // A zero-duration retarget snaps so reduced motion reaches the same final state.
    Eased snapped;
    snapped.set(1.0, 0.0);
    snapped.retarget(1.0, 1.0, 0.0, wipe_ease);
    CHECK(snapped.value(1.0, wipe_ease) == doctest::Approx(1.0));

    RequestGate gate;
    const auto older = gate.issue();
    const auto newer = gate.issue();
    CHECK_FALSE(gate.is_latest(older));
    CHECK(gate.is_latest(newer));
    gate.reset();
    CHECK_FALSE(gate.is_latest(newer));
}

TEST_CASE("Lobby scene reveal follows the picker edge for touch and reversal")
{
    using namespace aimval::lobby_motion;
    constexpr double width = 1280.0;
    const double rest_top = scene_edge_left + scene_edge_width * scene_slash_top;
    const double rest_bottom = scene_edge_left + scene_edge_width * scene_slash_bottom;
    const double slant = rest_top - rest_bottom;

    // Fully open: the whole shell is covered. Fully closed: the line sits past
    // the right edge and the side and stage stay untouched.
    const auto open = reveal_line(1.0, width);
    CHECK(open.top == doctest::Approx(rest_top));
    CHECK(open.bottom == doctest::Approx(rest_bottom));
    CHECK(reveal_line(0.0, width).bottom > width);

    // The line moves left as the picker opens and keeps the picker slant.
    double previous_top = width * 2;
    for (int i = 0; i <= 10; ++i) {
        const auto line = reveal_line(i / 10.0, width);
        CHECK(line.top <= previous_top);
        CHECK(line.top - line.bottom == doctest::Approx(slant));
        CHECK(line.top >= line.bottom);
        previous_top = line.top;
    }

    // A retarget reversed mid wipe reads the same line for the same progress.
    Eased timer;
    timer.retarget(0.0, 1.0, picker_wipe, wipe_ease);
    const double shown = timer.value(0.18, wipe_ease);
    const auto before = reveal_line(shown, width);
    timer.retarget(0.18, 0.0, picker_wipe, wipe_ease);
    const auto after = reveal_line(timer.value(0.18, wipe_ease), width);
    CHECK(after.top == doctest::Approx(before.top));
    CHECK(after.bottom == doctest::Approx(before.bottom));

    // Windows narrower than the fan clamp travel instead of placing the line left.
    const auto narrow = reveal_line(1.0, 200.0);
    CHECK(narrow.top == doctest::Approx(rest_top));
    CHECK(narrow.bottom == doctest::Approx(rest_bottom));
}

TEST_CASE("Lobby intro holds the scene wipe until the first preview is prepared")
{
    using namespace aimval::lobby_motion;
    Intro intro;
    intro.open(0.0, false, true);

    // The fan starts at once, but a cold scene leaves the wipe and the lobby alone.
    CHECK(intro.fan_at(0.0) == doctest::Approx(0.0));
    CHECK(intro.scene_at(0.0) == doctest::Approx(0.0));
    const double fan_mid = intro.fan_at(0.2);
    CHECK(fan_mid > 0.0);
    CHECK(fan_mid < 1.0);
    CHECK(intro.scene_at(0.2) == doctest::Approx(0.0));
    CHECK(intro.fan_at(picker_wipe) == doctest::Approx(1.0));

    // Only the first prepared scene may start the wipe, and it starts once.
    CHECK(intro.start_scene(0.30, true));
    CHECK_FALSE(intro.start_scene(0.31, true));
    CHECK(intro.scene_at(0.30) == doctest::Approx(0.0));
    CHECK(intro.scene_at(0.30 + picker_wipe) == doctest::Approx(1.0));

    // A warm scene joins the fan at open time.
    Intro warm;
    warm.open(1.0, true, true);
    CHECK(warm.scene_at(1.0) == doctest::Approx(0.0));
    CHECK(warm.scene_at(1.0 + picker_wipe) == doctest::Approx(1.0));
    CHECK_FALSE(warm.start_scene(1.5, true));
}

TEST_CASE("Lobby intro reverses from the displayed value and settles after cancel")
{
    using namespace aimval::lobby_motion;
    Intro intro;
    intro.open(0.0, false, true);
    const double fan_shown = intro.fan_at(0.2);
    intro.close(0.2, true);
    CHECK(intro.fan_at(0.2) == doctest::Approx(fan_shown));
    CHECK(intro.scene_at(0.2) == doctest::Approx(0.0));
    CHECK_FALSE(intro.settled_closed(0.2));

    // Repeating the cancel every frame must not restart the reversal.
    intro.close(0.3, true);
    CHECK(intro.settled_closed(0.2 + picker_wipe + 0.01));
    CHECK(intro.fan_at(0.2 + picker_wipe) == doctest::Approx(0.0));

    // Cancelling after the scene is up reverses both layers from their values.
    Intro open;
    open.open(1.0, true, true);
    const double scene_shown = open.scene_at(1.2);
    open.close(1.2, true);
    CHECK(open.scene_at(1.2) == doctest::Approx(scene_shown));
    CHECK_FALSE(open.settled_closed(1.2));
    CHECK(open.settled_closed(1.2 + picker_wipe + 0.01));
}

TEST_CASE("Lobby intro with reduced motion reaches the same final state immediately")
{
    using namespace aimval::lobby_motion;
    Intro intro;
    intro.open(0.0, false, false);
    CHECK(intro.fan_at(0.0) == doctest::Approx(1.0));
    CHECK(intro.scene_at(0.0) == doctest::Approx(0.0));

    CHECK(intro.start_scene(0.1, false));
    CHECK(intro.scene_at(0.1) == doctest::Approx(1.0));

    intro.close(0.2, false);
    CHECK(intro.settled_closed(0.2));
    CHECK(intro.fan_at(0.2) == doctest::Approx(0.0));
    CHECK(intro.scene_at(0.2) == doctest::Approx(0.0));
}

TEST_CASE("Lobby scene queue coalesces hover storms and survives reset")
{
    using namespace aimval::lobby_motion;
    SceneQueue queue;

    queue.request("ascent");
    CHECK(queue.has_work());
    CHECK(queue.next() == "ascent");
    CHECK_FALSE(queue.has_work());
    CHECK(queue.finish("ascent"));
    CHECK(queue.take() == "ascent");
    CHECK_FALSE(queue.has_result());

    // A B A while A is still running must not start a second A build.
    queue.request("ascent");
    CHECK(queue.next() == "ascent");
    queue.request("bonsai");
    queue.request("ascent");
    CHECK_FALSE(queue.has_work());
    CHECK(queue.finish("ascent"));
    CHECK(queue.take() == "ascent");

    // A completion for an older target is stale once another row is wanted.
    queue.request("ascent");
    CHECK(queue.next() == "ascent");
    queue.request("bonsai");
    CHECK_FALSE(queue.finish("ascent"));
    CHECK_FALSE(queue.has_result());
    CHECK(queue.has_work());
    CHECK(queue.next() == "bonsai");

    // Reset drops the target but keeps the running build, so asking for the
    // same scene reuses it instead of writing the cache file twice.
    queue.reset();
    CHECK_FALSE(queue.has_work());
    queue.request("bonsai");
    CHECK_FALSE(queue.has_work());
    CHECK(queue.finish("bonsai"));
    CHECK(queue.take() == "bonsai");

    // A discarded result can be prepared again.
    CHECK(queue.finish("bonsai"));
    queue.discard_result();
    CHECK_FALSE(queue.has_result());
    CHECK(queue.has_work());

    queue.reset();
    queue.request("");
    CHECK(queue.next() == "all");
}
