#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include "av/sim/playlist.hpp"

TEST_CASE("Playlist countdown arc progress and plural labels")
{
    CHECK(av::sim::playlist_countdown_progress(6.0) == 1.0);
    CHECK(av::sim::playlist_countdown_progress(5.0) == 1.0);
    CHECK(av::sim::playlist_countdown_progress(2.5) == 0.5);
    CHECK(av::sim::playlist_countdown_progress(1.0) == 0.2);
    CHECK(av::sim::playlist_countdown_progress(0.0) == 0.0);
    CHECK(av::sim::playlist_countdown_progress(-1.0) == 0.0);

    CHECK(av::sim::playlist_plural(0, "round") == "0 rounds");
    CHECK(av::sim::playlist_plural(1, "round") == "1 round");
    CHECK(av::sim::playlist_plural(2, "round") == "2 rounds");
    CHECK(av::sim::playlist_plural(1, "drill") == "1 drill");
    CHECK(av::sim::playlist_plural(2, "drill") == "2 drills");
}

#include <filesystem>
#include <fstream>
#include <random>

TEST_CASE("Coach playlist preserves existing lists and deduplicates ordered drills")
{
    using namespace av::sim;
    const Playlist existing{"coach_1", "Ada picks", {{"other", 1}}};
    const auto made = coach_playlist({existing}, "Ada", {"abcd", "efgh", "abcd"});
    REQUIRE(made.has_value());
    CHECK(made->name == "Ada picks (2)");
    CHECK(made->id == "coach_2");
    CHECK((made->items == std::vector<PlaylistItem>{{"abcd", 1}, {"efgh", 1}}));
    CHECK(coach_playlist({existing, *made}, "Ada", {"abcd", "efgh", "abcd"}) == made);
    CHECK_FALSE(coach_playlist({}, "", {"abcd"}));
    CHECK_FALSE(coach_playlist({}, "Ada", {}));
    CHECK_FALSE(coach_playlist({}, "Ada", {"bad!"}));
    const auto unicode = coach_playlist({}, std::string(39, 'a') + "\xc3\xa9", {"abcd"});
    REQUIRE(unicode.has_value());
    CHECK(unicode->name == std::string(39, 'a') + "\xc3\xa9");
}

TEST_CASE("Playlist storage, share codes and queue")
{
    const auto dir = std::filesystem::path(AV_TEST_SCRATCH) / "playlists";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    av::sim::Playlist playlist{"one", "Practice", {{"abcd", 2}, {"efgh", 1}}, true, false};
    const auto file = dir / "es-playlists-v1.json";
    av::sim::save_playlists(file, {playlist});
    CHECK(av::sim::load_playlists(file) == std::vector{playlist});
    av::sim::save_playlists(file, {playlist, playlist});
    CHECK(av::sim::load_playlists(file).size() == 2);
    av::sim::save_playlists(file, {playlist});
    CHECK(av::sim::load_playlists(file) == std::vector{playlist});
    const auto shared = av::sim::decode_playlist_share_code(av::sim::playlist_share_code(playlist));
    REQUIRE(shared.has_value());
    CHECK(shared->name == playlist.name);
    CHECK(shared->items == playlist.items);
    CHECK_FALSE(av::sim::decode_playlist_share_code("PL1.invalid!").has_value());
    const auto upstream = av::sim::decode_playlist_share_code(
        "PL1.eyJuIjoiVGVzdCIsImQiOltbImFiY2QiLDJdLFsiZWZnaCIsMTBdXX0=");
    REQUIRE(upstream.has_value());
    CHECK(upstream->name == "Test");
    CHECK((upstream->items == std::vector<av::sim::PlaylistItem>{{"abcd", 2}, {"efgh", 9}}));
    CHECK(av::sim::playlist_minutes(playlist) == 4);
    std::mt19937 random(12);
    CHECK(av::sim::playlist_queue(playlist, random) == playlist.items);
    playlist.shuffle = true;
    auto queue = av::sim::playlist_queue(playlist, random);
    CHECK(queue.size() == 2);
    CHECK((queue[0] == playlist.items[0] || queue[0] == playlist.items[1]));
    CHECK(queue[0] != queue[1]);
    std::size_t index = 0;
    int round = 0;
    CHECK(av::sim::playlist_advance(playlist.items, index, round));
    CHECK(index == 0);
    CHECK(round == 1);
    CHECK(av::sim::playlist_advance(playlist.items, index, round));
    CHECK(index == 1);
    CHECK(round == 0);
    CHECK_FALSE(av::sim::playlist_advance(playlist.items, index, round));

    av::sim::DrillHistory history(dir);
    av::sim::DrillResult run;
    run.complete = true;
    run.rank = "gold";
    run.score = 300;
    run.time = 12;
    run.endReason = "cleared";
    history.append("abcd", run);
    run.score = 400;
    run.time = 5;
    run.endReason = "died";
    history.append("abcd", run);
    const auto runs = history.all_runs();
    CHECK(av::sim::playlist_best(runs, {"abcd"}, false) == 400);
    CHECK(av::sim::playlist_best(runs, {"abcd"}, true) == 12);
    CHECK_FALSE(av::sim::playlist_best(runs, {"other"}, false).has_value());
    const auto broken = dir / "broken.json";
    std::ofstream(broken) << "not json";
    CHECK_THROWS((void)av::sim::load_playlists(broken));
}

TEST_CASE("Playlist estimates follow the playable queue and live length overrides")
{
    using namespace av::sim;
    const Playlist list{"clock", "Mixed", {{"same", 2}, {"same", 1, 30}, {"lost", 9, 300}}};
    std::map<std::string, LobbyDrillEntry> catalog;
    DrillTweaksMap tweaks;
    CHECK(playlist_minutes(list, catalog, tweaks) == 0);
    catalog["same"].duration = 45;
    CHECK(playlist_minutes(list, catalog, tweaks) == 2);
    tweaks["same"].seconds = 120;
    CHECK(playlist_minutes(list, catalog, tweaks) == 5); // 120 + 120 + 30
    tweaks["same"].seconds = 123; // Not a selectable duration.
    CHECK(playlist_minutes(list, catalog, tweaks) == 2);
}

TEST_CASE("Playlist durations survive disk, legacy PL1 readers, repeats and shuffle")
{
    using namespace av::sim;
    const auto file = std::filesystem::path(AV_TEST_SCRATCH) / "playlist-lengths" / "playlists.json";
    const Playlist list{"intervals", "Intervals", {{"same", 2, 30}, {"same", 1, 120}, {"last", 1}}};
    save_playlists(file, {list});
    CHECK(load_playlists(file) == std::vector{list});
    CHECK(playlist_minutes(list) == 4); // 30 + 30 + 120 + 75 estimated

    // PL1 readers in openVaim e2f5531 destructure [code, rounds] and ignore extra fields.
    const std::string code = "PL1.eyJkIjpbWyJzYW1lIiwyLDMwXSxbInNhbWUiLDEsMTIwXSxbImxhc3QiLDFdXSwibiI6IkludGVydmFscyJ9";
    CHECK(playlist_share_code(list) == code);
    const auto decoded = decode_playlist_share_code(code);
    REQUIRE(decoded.has_value());
    CHECK(decoded->items == list.items);
    auto shuffled = list;
    shuffled.shuffle = true;
    std::mt19937 random(321);
    CHECK(std::ranges::is_permutation(playlist_queue(shuffled, random), list.items));

    const auto queue = playlist_queue(list, random);
    std::vector<int> observed;
    std::size_t index = 0;
    int round = 0;
    do {
        REQUIRE(index < queue.size());
        const auto launch = playlist_tweaks(std::nullopt, 60, queue[index].secs);
        observed.push_back(launch ? launch->seconds : 60);
    } while (playlist_advance(queue, index, round));
    CHECK((observed == std::vector<int>{30, 30, 120, 60}));
    CHECK_FALSE(playlist_advance(queue, index, round));
    CHECK(index == queue.size());
}

TEST_CASE("Playlist length steps include custom defaults without overwriting lobby picks")
{
    using namespace av::sim;
    DrillTweaks lobby;
    lobby.seconds = 90;
    lobby.heads = true;
    lobby.trSpeed = "fast";
    const auto before = lobby;
    const auto length = playlist_length(45, lobby.seconds, 45);
    REQUIRE(length.has_value());
    CHECK(length->base == 90);
    CHECK(length->shorter == 30);
    CHECK(length->current == 45);
    CHECK(length->longer == 60);
    const auto picked = playlist_tweaks(lobby, 45, 45);
    REQUIRE(picked.has_value());
    CHECK(picked->seconds == 0);
    CHECK(picked->heads);
    CHECK(picked->trSpeed == "fast");
    DrillFile drill;
    drill.doc.rules.duration = 45;
    drill.item.name = "Aim Rush - Layout 1";
    apply_drill_tweaks(drill, *picked);
    CHECK(drill.doc.rules.duration == 45);
    const auto changed = playlist_tweaks(lobby, 45, 180);
    REQUIRE(changed.has_value());
    apply_drill_tweaks(drill, *changed);
    CHECK(drill.doc.rules.duration == 180);
    CHECK(lobby == before);
    CHECK(playlist_tweaks(lobby, 45, 0) == before);
    CHECK(playlist_tweaks(lobby, 45, 46) == before);
    CHECK_FALSE(playlist_length(0, 90, 30).has_value());
    CHECK_FALSE(playlist_tweaks(std::nullopt, 0, 30).has_value());
    CHECK_FALSE(playlist_tweaks(std::nullopt, 60, 60).has_value());
}

TEST_CASE("Playlist optional durations tolerate malformed and legacy fields")
{
    using namespace av::sim;
    const auto file = std::filesystem::path(AV_TEST_SCRATCH) / "playlist-legacy.json";
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file) << R"([{"id":"list","name":"Legacy","items":[
        {"code":"none","rounds":2},{"code":"text","secs":"30","rounds":"2"},
        {"code":12},{"code":"over","secs":34359738368,"rounds":34359738368},{"code":"zero","secs":-1}]}])";
    const auto lists = load_playlists(file);
    REQUIRE(lists.size() == 1);
    CHECK((lists.front().items == std::vector<PlaylistItem>{{"none", 2}, {"text", 1}, {"over", 9}, {"zero", 1}}));
    const auto shared = decode_playlist_share_code(
        "PL1.eyJkIjpbWyJzYW1lIiwxLCIzMCJdLFsib3ZlciIsMSwzNDM1OTczODM2OF0sWyJ6ZXJvIiwxLC0xXV0sIm4iOiJJbnZhbGlkIHNlY29uZHMifQ==");
    REQUIRE(shared.has_value());
    CHECK((shared->items == std::vector<PlaylistItem>{{"same", 1}, {"over", 1}, {"zero", 1}}));
}

TEST_CASE("Playlist prior best advances once per committed attempt, including retries")
{
    using namespace av::sim;
    std::vector<DrillHistory::RunSummary> runs;
    const std::vector<std::string> versions{"easy", "hard"};
    DrillHistory::RunSummary row{1, "easy", "gold", 40, 5, {}, "time"};
    const auto first = playlist_record_result(runs, versions, false, row);
    REQUIRE(first.has_value());
    CHECK_FALSE(first->priorBest.has_value());
    CHECK(first->value == 40);
    CHECK_FALSE(playlist_record_result(runs, versions, false, row).has_value());
    CHECK(runs.size() == 1);
    row.id = 2;
    row.score = 50;
    const auto retry = playlist_record_result(runs, versions, false, row);
    REQUIRE(retry.has_value());
    CHECK(retry->priorBest == 40);
    CHECK(retry->value == 50);
    row.id = 3;
    row.drill = "hard";
    row.score = 45;
    // A sibling contributes to the PB but cannot be credited to the wrong row.
    CHECK_FALSE(playlist_record_result(runs, versions, false, row).has_value());
    const auto next = playlist_record_result(runs, {"hard", "easy"}, false, row);
    REQUIRE(next.has_value());
    CHECK(next->priorBest == 50);
    row.id = 1;
    CHECK_FALSE(playlist_record_result(runs, {"hard"}, false, row).has_value());
    CHECK(runs.size() == 3);
}

TEST_CASE("Playlist timed failures cannot become a best when the next attempt clears")
{
    using namespace av::sim;
    std::vector<DrillHistory::RunSummary> runs;
    DrillHistory::RunSummary row{1, "time", "gold", 100, 2, {}, "died"};
    const auto failed = playlist_record_result(runs, {"time"}, true, row);
    REQUIRE(failed.has_value());
    CHECK_FALSE(failed->value.has_value());
    row.id = 2;
    row.time = 15;
    row.endReason = "cleared";
    const auto first = playlist_record_result(runs, {"time"}, true, row);
    REQUIRE(first.has_value());
    CHECK_FALSE(first->priorBest.has_value());
    row.id = 3;
    row.time = 12;
    const auto improved = playlist_record_result(runs, {"time"}, true, row);
    REQUIRE(improved.has_value());
    CHECK(improved->priorBest == 15);
    CHECK(improved->value == 12);
}

TEST_CASE("Playlist history owns each run's order, labels, scoring rules and planned rounds")
{
    using namespace av::sim;
    using nlohmann::json;
    PlaylistRun run{"Old name", 1700000000100LL, 94, {
        {"same", "Original", false, 2, false, {35, 85}},
        {"gone", "Deleted drill", true, 3, false, {12.75, std::nullopt, 9.25}},
        {"same", "Original", false, 3, true, {0}},
        {"last", "Unplayed", false, 1, false, {}}
    }};
    const auto saved = playlist_run_json("first", run);
    CHECK(saved.at("total").get<double>() == 120);
    CHECK(saved.at("items").at(1).at("scores").at(1).is_null());
    run.name = "New name";
    run.items = {{"changed", "New drill", false, 1, false, {20}}};
    const auto history = playlist_history(json::array({
        playlist_run_json("first", run), playlist_run_json("other", run), saved}));
    REQUIRE(history.size() == 2);
    REQUIRE(history.at("first").size() == 2);
    CHECK(history.at("other").size() == 1);
    CHECK(history.at("first").front().name == "New name");
    CHECK_FALSE(history.at("first").front().partial());
    const auto& old = history.at("first").back();
    CHECK(old.name == "Old name");
    CHECK(old.at == 1700000000100LL);
    CHECK(old.secs == 94);
    CHECK(old.total() == 120);
    CHECK(old.partial());
    REQUIRE(old.items.size() == 4);
    CHECK(old.items[0].best() == 85);
    CHECK(old.items[1].code == "gone");
    CHECK(old.items[1].name == "Deleted drill");
    CHECK(old.items[1].timed);
    CHECK(old.items[1].best() == 9.25);
    REQUIRE(old.items[1].scores.size() == 3);
    CHECK_FALSE(old.items[1].scores[1].has_value());
    CHECK(old.items[2].rounds == 3);
    CHECK(old.items[2].skipped);
    CHECK(old.items[2].best() == 0);
    CHECK(old.items[3].scores.empty());
    CHECK_FALSE(old.items[3].best().has_value());
}

TEST_CASE("Legacy playlist runs preserve failed attempts without turning seconds into points")
{
    using namespace av::sim;
    const auto history = playlist_history(nlohmann::json::parse(R"([
        {"pid":"one","name":"Timed","secs":12,"total":0,"items":[
            {"code":"fail","name":"Timed","timed":true,"scores":[null,null]}]},
        {"pid":"one","name":"Mixed","total":999,"items":[
            {"code":"time","timed":true,"scores":[null,7]},
            {"code":"zero","timed":false,"scores":[0]}]}
    ])"));
    REQUIRE(history.at("one").size() == 2);
    const auto& failed = history.at("one").front();
    REQUIRE(failed.items.size() == 1);
    CHECK(failed.items.front().rounds == 0);
    CHECK(failed.items.front().scores.size() == 2);
    CHECK_FALSE(failed.items.front().best().has_value());
    CHECK_FALSE(failed.total().has_value());
    CHECK_FALSE(failed.partial());
    const auto& mixed = history.at("one").back();
    CHECK(mixed.total() == 0);
    CHECK(mixed.items.front().best() == 7);
}

TEST_CASE("Malformed playlist history cannot hide later runs or manufacture records")
{
    using namespace av::sim;
    const auto history = playlist_history(nlohmann::json::parse(R"([
        null, [], {"pid":7}, {"pid":"bad","items":{}},
        {"pid":"one","at":18446744073709551615,"secs":-2,"items":[null, {},
            {"timed":true,"scores":[-5,1e100,"bad",13.5]},
            {"timed":false,"scores":[44],"rounds":2}]}
    ])"));
    REQUIRE(history.size() == 1);
    REQUIRE(history.at("one").size() == 1);
    const auto& run = history.at("one").front();
    REQUIRE(run.items.size() == 2);
    CHECK(run.at == 0);
    CHECK(run.secs == 0);
    CHECK(run.items.front().scores.size() == 4);
    CHECK(run.items.front().best() == 13.5);
    CHECK(run.total() == 44);
    CHECK(run.partial());
}

TEST_CASE("Playlist capture fixture")
{
    const auto root = std::filesystem::path(AV_TEST_SCRATCH) / "playlist-capture" / "AimVal";
    av::sim::save_playlists(root / "es-playlists-v1.json", {
        {"fixture1", "Warmup", {{"36afa3da2e3134c5", 2}, {"becafa3cd2560b03", 1}}, true, false},
        {"fixture2", "Practice", {{"bcc026278b45c206", 3}}, false, true},
    });
    CHECK(av::sim::load_playlists(root / "es-playlists-v1.json").size() == 2);
}

TEST_CASE("Playlist countdown pauses during replay")
{
    using namespace std::chrono_literals;
    const std::chrono::steady_clock::time_point start{};
    auto deadline = start + 5s;
    auto opened = start + 2s;
    CHECK(av::sim::playlist_remaining(deadline, start, false, opened) == 5.0);
    CHECK(av::sim::playlist_remaining(deadline, start + 12s, true, opened) == 3.0);
    av::sim::playlist_resume(deadline, opened, start + 12s);
    CHECK(av::sim::playlist_remaining(deadline, start + 12s, false, opened) == 3.0);
    opened = start + 13s;
    CHECK(av::sim::playlist_remaining(deadline, start + 20s, true, opened) == 2.0);
    av::sim::playlist_resume(deadline, opened, start + 20s);
    CHECK(av::sim::playlist_remaining(deadline, start + 20s, false, opened) == 2.0);
    CHECK(av::sim::playlist_remaining(deadline, start + 22s, false, opened) == 0.0);
}
