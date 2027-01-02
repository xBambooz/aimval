#include "../client/scoreboard.hpp"

#include <doctest/doctest.h>
#include <limits>
#include <set>

TEST_CASE("Manual ranks parse only known tiers and exact game sessions")
{
    using namespace aimval;
    using nlohmann::json;
    CHECK(read_player_ranks(json::object()).empty());
    CHECK(read_player_ranks(json{{"playerRanks", false}}).empty());
    const auto ranks = read_player_ranks(json::parse(R"({"playerRanks":{
        "3":0,"4":26,"5":-1,"6":1,"7":2,"8":99,"9":"26","10":26.0,"11garbage":27,
        "0":3,"010":26,"18446744073709551615":27,"18446744073709551616":27}})"));
    REQUIRE(ranks.size() == 3);
    CHECK(ranks.at(3) == 0);
    CHECK(ranks.at(4) == 26);
    CHECK(ranks.at(std::numeric_limits<std::uint64_t>::max()) == 27);
}

TEST_CASE("Manual player rank icons cover each tier and fit next to the portrait")
{
    using namespace aimval;
    std::set<unsigned> textures;
    for (unsigned tier = 0; tier < player_rank_icons.size(); ++tier) {
        if (const auto* icon = player_rank_icon(tier)) {
            CHECK(icon->label.ends_with(" (manual)"));
            CHECK(textures.insert(icon->texture).second);
        }
    }
    CHECK(textures.size() == 26);
    CHECK(player_rank_color(12) == 0xe8b84a);
    CHECK(player_rank_color(23) == 0x3fc07a);
    CHECK(player_rank_color(27) == 0xffe08a);
    CHECK(player_rank_color(no_player_rank) == 0);
    for (const auto scale : {720.f / 1080.f, 1.f, 1440.f / 1080.f}) {
        const auto bounds = player_rank_bounds(100.f, 40.f, 34.f * scale, scale, 275, 256);
        CHECK(bounds.x == doctest::Approx(100.f + scale));
        CHECK(bounds.y + bounds.height * .5f == doctest::Approx(40.f));
        CHECK(bounds.width == doctest::Approx(34.f * scale));
        CHECK(bounds.width / bounds.height == doctest::Approx(275.f / 256.f));
    }
}

TEST_CASE("Manual rank uses the same player identity in Arena, Duels and Deathmatch")
{
    using namespace aimval;
    const auto ranks = read_player_ranks(nlohmann::json::parse(R"({"playerRanks":{"42":26,"43":27}})"));

    DuelScoreboardInput duel;
    duel.sessions[1] = 42;
    duel.names[1] = "Rival";
    duel.agents[1] = "vulcan";
    duel.agent_colors[1] = 2;
    duel.ping[1] = 37.;
    const auto board = make_duel_scoreboard(duel, ranks);
    const auto arena = make_scoreboard_row(42, "Rival", "vulcan", 2, 37., ranks);
    const auto deathmatch = make_scoreboard_row(42, deathmatch_actor_name(42, false, "Rival"),
                                                "vulcan", 2, 37., ranks);
    const auto enemy = std::ranges::find(board.teams, ScoreboardTeamTone::enemy, &ScoreboardTeam::tone);
    REQUIRE(enemy != board.teams.end());
    for (const auto* row : {&enemy->rows.front(), &arena, &deathmatch}) {
        CHECK(row->session == 42);
        CHECK(row->name == "Rival");
        CHECK(row->agent == "vulcan");
        CHECK(row->agent_color == 2);
        CHECK(row->ping == "37 ms");
        CHECK(row->rank == 26);
    }
    CHECK(make_scoreboard_row(0, "Radiant Bot 1", "vulcan", 0, 0., ranks).rank == no_player_rank);
    CHECK(make_scoreboard_row(43, "Rival", "", -1, {}, ranks).rank == 27);
    CHECK(make_scoreboard_row(44, "Rival", "vulcan", 2, {}, ranks).rank == no_player_rank);
    const auto without_ranks = make_duel_scoreboard(duel);
    CHECK(without_ranks.teams[enemy - board.teams.begin()].rows.front().rank == no_player_rank);
}
