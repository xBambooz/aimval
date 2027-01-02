#include "../client/killfeed.hpp"
#include "../client/duel_scoreboard.hpp"
#include "../client/moderation.hpp"
#include "../client/scoreboard.hpp"

#include <doctest/doctest.h>
#ifndef _WIN32
#include <SDL3/SDL_video.h>
#endif

#include <ostream>
#include <vector>


using namespace aimval;

TEST_CASE("Scoreboard uses either configured key and respects unbound slots")
{
    const nlohmann::json binds{{"scoreboard", {162, 6}}};
    CHECK(scoreboard_bind_down(binds, 0, [](unsigned key) { return key == 162; }));
    CHECK(scoreboard_bind_down(binds, 0, [](unsigned key) { return key == 6; }));
    CHECK_FALSE(scoreboard_bind_down(binds, 0, [](unsigned key) { return key == 9; }));
    const nlohmann::json wheel{{"scoreboard", {0, 256}}};
    CHECK(scoreboard_bind_down(wheel, -1, [](unsigned) { return false; }));
    CHECK_FALSE(scoreboard_bind_down(wheel, 1, [](unsigned) { return true; }));
}

TEST_CASE("Scoreboard cursor only selects visible names and consumes the recapture sample")
{
    ScoreboardCursor cursor;
    CHECK_FALSE(cursor.active(false, true, false, false, true));
    CHECK(cursor.active(true, true, false, false, true));
    CHECK(cursor.suppress(false, true, true));
    CHECK(cursor.active(true, true, false, true, false));
    CHECK(cursor.suppress(true, true, false));

    ScoreboardHits hits;
    hits.offset_x = 40;
    hits.offset_y = 20;
    hits.names = {{10, 10, 90, 30, 71, "Same"}, {10, 35, 90, 55, 72, "Same"}};
    CHECK_FALSE(hits.right_click(false, 50, 30));
    CHECK_FALSE(hits.right_click(true, 49, 30));
    CHECK_FALSE(hits.right_click(true, 130, 30));
    CHECK_FALSE(hits.right_click(true, 50, 50));
    auto first = hits.right_click(true, 50, 30);
    auto second = hits.right_click(true, 129, 74);
    REQUIRE(first);
    REQUIRE(second);
    CHECK(first->session == 71);
    CHECK(second->session == 72);

    CHECK_FALSE(cursor.active(true, false, false, true, false));
    CHECK_FALSE(cursor.active(true, true, true, true, false));
    CHECK_FALSE(cursor.active(true, true, false, true, true));
    CHECK_FALSE(cursor.active(false, true, false, true, false));
    CHECK(cursor.suppress(true, false, false));
    CHECK_FALSE(cursor.capture(true, false, false));
    CHECK(cursor.suppress(false, false, false));
    CHECK(cursor.capture(true, false, true));
    CHECK(cursor.suppress(false, false, true));
    CHECK_FALSE(cursor.suppress(false, false, true));
    CHECK_FALSE(cursor.capture(true, true, true));
    CHECK_FALSE(cursor.capture(false, false, true));
    CHECK(cursor.suppress(true, false, false));
    CHECK_FALSE(cursor.suppress(false, false, false, false));
    CHECK_FALSE(cursor.reacquire);
}

TEST_CASE("Scoreboard window routes cursor messages and cancels queued actions")
{
#ifdef _WIN32
    struct MessageWindow {
        HWND handle = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0,
            HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
        ~MessageWindow() { if (handle) DestroyWindow(handle); }
    } window;
    REQUIRE(window.handle);
    const HWND handle = window.handle;
#else
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("", 320, 320, SDL_WINDOW_HIDDEN), SDL_DestroyWindow);
    const HWND handle = window.get();
    if (!handle) {
        MESSAGE("This test needs a desktop session");
        return;
    }
#endif
    ScoreboardMenu menu(handle);
    const auto send = [&](UINT message, WPARAM wp = 0, LPARAM lp = 0) {
        SendMessageW(handle, message, wp, lp);
    };

    send(WM_MBUTTONDOWN);
    CHECK_FALSE(menu.take_middle());
    menu.hits = std::make_shared<ScoreboardHits>();
    for (int press = 0; press < 2; ++press) {
        send(WM_MBUTTONDOWN);
        send(WM_MBUTTONUP);
        CHECK(menu.take_middle());
        CHECK_FALSE(menu.take_middle());
    }
    send(WM_KEYDOWN, VK_ESCAPE, 1L << 30);
    CHECK_FALSE(menu.take_escape());
    send(WM_KEYDOWN, VK_ESCAPE);
    CHECK(menu.take_escape());

    send(WM_LBUTTONDOWN, 0, MAKELPARAM(-5, 171));
    send(WM_LBUTTONUP);
    send(WM_LBUTTONDOWN, 0, MAKELPARAM(100, 100));
    send(WM_LBUTTONUP);
    send(WM_MOUSEMOVE, 0, MAKELPARAM(100, 100));
    const auto left = menu.take_left_click();
    REQUIRE(left);
    CHECK(left->x == -5);
    CHECK(left->y == 171);
    CHECK_FALSE(menu.take_left_click());

    menu.hits->names = {{20, 80, 70, 110, 71, "Player"}};
    send(WM_RBUTTONDOWN, 0, MAKELPARAM(35, 91));
    send(WM_RBUTTONUP);
    const auto right = menu.take_right_click();
    REQUIRE(right);
    CHECK(menu.hits->right_click(true, float(right->x), float(right->y)));
    menu.hits->names.clear();
    CHECK_FALSE(menu.hits->right_click(true, float(right->x), float(right->y)));

    for (const UINT interruption : {WM_KILLFOCUS, WM_SIZE}) {
        send(WM_RBUTTONDOWN, 0, MAKELPARAM(35, 91));
        send(interruption);
        send(WM_LBUTTONDOWN);
        send(WM_MBUTTONDOWN);
        CHECK(menu.focus_interrupted());
        CHECK_FALSE(menu.take_right_click());
        CHECK_FALSE(menu.take_left_click());
        CHECK_FALSE(menu.take_middle());
        menu.reset();
        CHECK_FALSE(menu.focus_interrupted());
        menu.hits = std::make_shared<ScoreboardHits>();
    }
}

namespace {


KillFeedEntry entry(double start)
{
    KillFeedEntry e;
    e.killer_name = "Player";
    e.victim_name = "Bot";
    e.weapon = "vandal";
    e.start = start;
    return e;
}

} // namespace


TEST_CASE("Killfeed plates follow the source gradient")
{
    CHECK(killfeed::plate_alpha(0.f) == 0.f);
    CHECK(killfeed::plate_alpha(.25f) == doctest::Approx(.3046875f));
    CHECK(killfeed::plate_alpha(.5f) == doctest::Approx(.5625f));
    CHECK(killfeed::plate_alpha(1.f) == 1.f);
}

TEST_CASE("Killfeed round badge starts at III and caps at X")
{
    constexpr std::array expected{"", "", "", "III", "IV", "V", "VI", "VII", "VIII", "IX", "X", "X"};
    for (unsigned number = 0; number < expected.size(); ++number) {
        CHECK(std::string_view(killfeed::round_kill_numeral(number)) == expected[number]);
    }
}

TEST_CASE("Killfeed palettes match the WBP_KillFeedRow_Base defaults")
{
    const auto self = killfeed_colors(KillFeedSide::self);
    CHECK(self.primary[0] == doctest::Approx(0xEE / 255.f));
    CHECK(self.primary[2] == doctest::Approx(0x89 / 255.f));
    const auto ally = killfeed_colors(KillFeedSide::ally);
    CHECK(ally.primary[1] == doctest::Approx(0xC3 / 255.f));
    const auto enemy = killfeed_colors(KillFeedSide::enemy);
    CHECK(enemy.primary[0] == doctest::Approx(0xF1 / 255.f));
    CHECK(enemy.tertiary[1] == doctest::Approx(0xCF / 255.f));
}

TEST_CASE("Killfeed participant colors and local border")
{
    CHECK(killfeed_participant_colors(KillFeedSide::self).primary == killfeed_colors(KillFeedSide::ally).primary);
    CHECK(killfeed_participant_colors(KillFeedSide::enemy).primary == killfeed_colors(KillFeedSide::enemy).primary);
    CHECK(killfeed_participant_colors(KillFeedSide::ally, true, true).primary == killfeed_colors(KillFeedSide::ally).secondary);
    CHECK(killfeed_me_border(KillFeedSide::self));
    CHECK_FALSE(killfeed_me_border(KillFeedSide::ally));
    CHECK_FALSE(killfeed_me_border(KillFeedSide::enemy));
    const KillFeedEntry teammate{.killer_side = KillFeedSide::ally, .victim_side = KillFeedSide::enemy};
    CHECK_FALSE(killfeed_me_border(teammate.killer_side));
    CHECK_FALSE(killfeed_me_border(teammate.victim_side));
}

TEST_CASE("Killfeed row flashes on entry, holds, then fades and rises")
{
    const auto e = entry(10.0);
    CHECK(killfeed::row_at(e, 10.0).flash == doctest::Approx(1.f));
    CHECK(killfeed::row_at(e, 10.0 + killfeed::flash_hold - 1e-4).flash == doctest::Approx(1.f));
    CHECK(killfeed::row_at(e, 10.0 + killfeed::flash_end).flash == doctest::Approx(0.f));
    const auto mid = killfeed::row_at(e, 10.0 + (killfeed::flash_hold + killfeed::flash_end) * .5);
    CHECK(mid.flash > 0.f);
    CHECK(mid.flash < 1.f);

    CHECK(killfeed::hold_seconds == doctest::Approx(5.0)); // EndKillFeedEntry timer
    const auto held = killfeed::row_at(e, 10.0 + killfeed::hold_seconds - .01);
    CHECK(held.alpha == doctest::Approx(1.f));
    CHECK(held.rise == doctest::Approx(0.f));
    const auto half = killfeed::row_at(e, 10.0 + killfeed::hold_seconds + killfeed::fade_seconds * .5);
    CHECK(half.alpha == doctest::Approx(.5f));
    CHECK(half.rise == doctest::Approx(killfeed::rise_pixels * .5f));
    const auto gone = killfeed::row_at(e, 10.0 + killfeed::hold_seconds + killfeed::fade_seconds);
    CHECK(gone.alpha == doctest::Approx(0.f));
    CHECK(gone.rise == doctest::Approx(killfeed::rise_pixels));
}

TEST_CASE("Killfeed rows expire when OutAnim ends and are capped to the newest")
{
    std::vector<KillFeedEntry> entries;
    for (int i = 0; i < 7; ++i) entries.push_back(entry(i * .1));
    const auto live = killfeed::rows(entries, 1.0);
    REQUIRE(live.size() == killfeed::max_rows);
    CHECK(live.front().start == doctest::Approx(.2));
    CHECK(live.back().start == doctest::Approx(.6));

    CHECK(killfeed::rows(entries, 0.6 + killfeed::lifetime() + .01).empty());
    CHECK(killfeed::rows(entries, -1.0).empty());
}

TEST_CASE("Killfeed wallbang needs a hole on the line before the victim")
{
    const killfeed::Point origin{0.f, 1.5f, 0.f};
    const killfeed::Point victim{10.f, 1.5f, 0.f};
    const std::vector<killfeed::Point> none;
    CHECK_FALSE(killfeed::through_wall(origin, victim, none));

    const std::vector<killfeed::Point> before{{4.f, 1.5f, 0.05f}};
    CHECK(killfeed::through_wall(origin, victim, before));

    const std::vector<killfeed::Point> behind{{12.f, 1.5f, 0.f}};
    CHECK_FALSE(killfeed::through_wall(origin, victim, behind));

    const std::vector<killfeed::Point> at_victim{{9.99f, 1.5f, 0.f}};
    CHECK_FALSE(killfeed::through_wall(origin, victim, at_victim));

    const std::vector<killfeed::Point> off_line{{4.f, 1.5f, 3.f}};
    CHECK_FALSE(killfeed::through_wall(origin, victim, off_line));

    const std::vector<killfeed::Point> behind_shooter{{-2.f, 1.5f, 0.f}};
    CHECK_FALSE(killfeed::through_wall(origin, victim, behind_shooter));
}

TEST_CASE("Duel killfeed formats all bot rank labels without trusting unknown ranks")
{
    constexpr std::array<std::string_view, 9> ranks{"iron", "bronze", "silver", "gold",
        "platinum", "diamond", "ascendant", "immortal", "radiant"};
    constexpr std::array<std::string_view, 9> names{"Iron Bot", "Bronze Bot", "Silver Bot",
        "Gold Bot", "Platinum Bot", "Diamond Bot", "Ascendant Bot", "Immortal Bot", "Radiant Bot"};
    for (std::size_t i = 0; i < ranks.size(); ++i) CHECK(killfeed::duel_bot_name(ranks[i]) == names[i]);
    CHECK(killfeed::duel_bot_name("") == "Bot");
    CHECK(killfeed::duel_bot_name("unknown") == "Bot");
    auto e = entry(0);
    e.victim_name = killfeed::duel_bot_name("immortal");
    CHECK(killfeed::row_at(e, .1).victim_name == "Immortal Bot");
    std::swap(e.killer_name, e.victim_name);
    CHECK(killfeed::row_at(e, .1).killer_name == "Immortal Bot");
}

TEST_CASE("Scoreboard access covers player-hosted duels, solo duels, drills and arena")
{
    CHECK(scoreboard_mode_for(false, true, false, false, true) == ScoreboardMode::pvp);
    CHECK(scoreboard_mode_for(false, true, false, true, false) == ScoreboardMode::duel);
    CHECK(scoreboard_mode_for(true, false, false, false, false) == ScoreboardMode::drill);
    CHECK(scoreboard_mode_for(false, true, true, false, false) == ScoreboardMode::arena);
    CHECK(scoreboard_mode_for(false, false, false, false, false) == ScoreboardMode::hidden);
    for (const auto mode : {ScoreboardMode::pvp, ScoreboardMode::duel, ScoreboardMode::drill,
                            ScoreboardMode::arena}) {
        CHECK(scoreboard_visible(mode, true, true, false, false, false));
        CHECK_FALSE(scoreboard_visible(mode, true, false, false, false, false));
        CHECK_FALSE(scoreboard_visible(mode, false, true, false, false, false));
        CHECK_FALSE(scoreboard_visible(mode, true, true, false, true, false));
        CHECK_FALSE(scoreboard_visible(mode, true, true, false, false, true));
        CHECK(scoreboard_visible(mode, false, false, true, false, false));
    }
    CHECK_FALSE(scoreboard_visible(ScoreboardMode::hidden, true, true, true, false, false));
    CHECK_FALSE(scoreboard_suppresses_combat(ScoreboardMode::drill, true, false));
    CHECK_FALSE(scoreboard_suppresses_combat(ScoreboardMode::duel, true, false));
    CHECK_FALSE(scoreboard_suppresses_combat(ScoreboardMode::pvp, true, false));
    CHECK_FALSE(scoreboard_suppresses_combat(ScoreboardMode::arena, true, false));
    CHECK_FALSE(scoreboard_suppresses_combat(ScoreboardMode::arena, false, true));
    CHECK(scoreboard_suppresses_combat(ScoreboardMode::arena, true, true));
}

TEST_CASE("Drill scoreboard shows player stats, bots and session info")
{
    DrillScoreboardInput in;
    in.player_name = "Bambooz";
    in.agent = "jett";
    in.weapon = "Vandal";
    in.drill_name = "Arena targets";
    in.rank = "Gold";
    in.map = "ascent";
    in.stats = {7, 1, 0, 12, 4};
    in.score = 1250;
    in.time = 12.5;
    in.targets = 7;
    in.targets_total = 10;
    in.expired = 1;
    in.shots = 20;
    in.bots = {{"Left", true}, {"Center", false}, {"Right", true}};
    const auto board = make_drill_scoreboard(in);
    CHECK(board.mode == ScoreboardMode::drill);
    CHECK(board.stat_label == "Score");
    REQUIRE(board.teams.size() == 2);
    REQUIRE(board.teams[0].rows.size() == 1);
    const auto& player = board.teams[0].rows[0];
    CHECK(player.name == "Bambooz");
    CHECK(player.agent == "jett");
    CHECK(player.kills == 7);
    CHECK(player.deaths == 1);
    CHECK(player.assists == 0);
    CHECK(player.stat == "1250");
    CHECK(player.loadout == "Vandal");
    CHECK(player.ping == "Local");
    CHECK(player.self);
    CHECK(board.teams[1].name == "Bots");
    REQUIRE(board.teams[1].rows.size() == 3);
    CHECK(board.teams[1].rows[0].name == "Center");
    CHECK_FALSE(board.teams[1].rows[0].alive);
    CHECK(board.teams[1].rows[0].loadout == "Down");
    CHECK(board.teams[1].rows[1].name == "Left");
    CHECK(board.teams[1].rows[1].loadout == "Alive");
    const auto info = [&](std::string_view label) {
        for (const auto& entry : board.info)
            if (entry.label == label) return entry.value;
        return std::string{};
    };
    CHECK(info("Drill") == "Arena targets");
    CHECK(info("Rank") == "Gold");
    CHECK(info("Targets").find("7 / 10") != std::string::npos);
    CHECK(info("Targets").find("1 expired") != std::string::npos);
    CHECK(info("Accuracy").find("60%") != std::string::npos);
    CHECK(info("Accuracy").find("4 headshots") != std::string::npos);
    CHECK(info("Bots") == "2 alive / 3");
}

TEST_CASE("Scoreboards show zero for empty numeric stats")
{
    const auto duel = make_duel_scoreboard({});
    const auto& player = duel.teams.front().rows.front();
    CHECK(player.kills == 0);
    CHECK(player.deaths == 0);
    CHECK(player.assists == 0);
    CHECK(player.stat == "0%");
    CHECK(player.ping == "-");
    CHECK(player.loadout == "-");
    const auto drill = make_drill_scoreboard({});
    CHECK(drill.teams.front().rows.front().stat == "0");
    const auto accuracy = std::ranges::find(drill.info, "Accuracy", &ScoreboardInfo::label);
    REQUIRE(accuracy != drill.info.end());
    CHECK(accuracy->value == "0%  (0 headshots)");
}

TEST_CASE("Duel scoreboard uses server result kills and all landed hit zones")
{
    using namespace av::net;
    std::map<std::uint32_t, DuelResult> results;
    DuelResult r;
    r.round = 1; r.reason = DuelEnd::elimination; r.winner = 1;
    r.shots[0].zoneHits = {1, 2, 1};
    results.emplace(1, r);
    results.emplace(1, r); // duplicate delivery
    r.round = 2; r.winner = 0; r.shots = {};
    results.emplace(2, r);
    r.round = 3; r.reason = DuelEnd::timeout; r.shots[1].zoneHits = {2, 1, 0};
    results.emplace(3, r);
    r.round = 4; r.reason = DuelEnd::skipped;
    results.emplace(4, r);
    const auto stats = duel_scoreboard_stats(results);
    CHECK(stats[0].kills == 2);
    CHECK(stats[0].deaths == 1);
    CHECK(stats[0].hits == 4);
    CHECK(stats[0].headshots == 1);
    CHECK(stats[0].streak == 0);
    CHECK(stats[1].kills == 1);
    CHECK(stats[1].deaths == 2);
    CHECK(stats[1].hits == 3);
    CHECK(stats[1].headshots == 2);
    CHECK(killfeed::duel_bot_name("nrg-zekken") == "NRG zekken Bot");
}
