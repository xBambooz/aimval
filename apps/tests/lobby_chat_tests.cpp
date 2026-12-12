#include "../client/lobby_chat.hpp"
#include "../client/duel_account.hpp"
#include "../client/duel_directory.hpp"

#include <doctest/doctest.h>

using namespace aimval;
using nlohmann::json;

TEST_CASE("Duel directory rejects forged ping, invalid codes and duplicate rooms")
{
    json arena{{"code", "ARENA2"}, {"name", "Arena"}, {"map", "ascent"}, {"arena", true},
               {"count", 8}, {"capacity", 8}, {"ping", 1}, {"gameUdpVersion", "old"}};
    auto bad = arena;
    bad["code"] = "ABC'23";
    const auto rows = directory::rooms(json::array({nullptr, bad, arena, arena,
        json{{"code", "ABC234"}, {"map", "ascent"}, {"name", "Private"}, {"address", "example.org"}}}));
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].at("ping") == -1);
    CHECK(directory::unavailable(rows[0]) == "Version mismatch");
    CHECK_FALSE(rows[1].contains("address"));
    CHECK_FALSE(rows[1].contains("secondsLeft"));
    arena.erase("gameUdpVersion");
    CHECK(directory::unavailable(directory::rooms(json::array({arena})).front()) == "Full");
    json reply{{"gameUdpVersion", std::string(av::net::gameUdpVersion)}, {"tickRate", av::net::tickRate},
               {"rooms", 0}, {"maxRooms", 1}, {"name", "Arena"}, {"tick", 42}};
    CHECK(directory::status(reply.dump()));
    reply.erase("tick");
    CHECK_FALSE(directory::status(reply.dump()));
    CHECK_FALSE(directory::status("garbage"));
}

TEST_CASE("Duel standings skip empty and invalid seasons")
{
    const auto seasons = json::array({"2025-Q4", "2026-Q5", nullptr, "2026-Q2", "2027-Q1"});
    CHECK(previous_season("2026-Q4", seasons) == "2026-Q2");
    CHECK(previous_season("2026-Q2", seasons) == "2025-Q4");
    CHECK(previous_season("2025-Q4", seasons).empty());
    CHECK(previous_season("lifetime", seasons).empty());
    CHECK(previous_season("2026-Q4", nullptr).empty());
}

TEST_CASE("Duel account restricts Discord redirects and cosmetic choices")
{
    const auto base = public_lobby(L"https://example.test/aimval/lobby/");
    const auto url = "https://discord.com/oauth2/authorize?client_id=1234&redirect_uri="
        "https%3A%2F%2Fexample.test%2Faimval%2Flobby%2Fcallback&response_type=code&scope=identify&state=" +
        std::string(48, 'a') + "&prompt=consent";
    CHECK(discord_url(url, base));
    CHECK_FALSE(discord_url(url, "https://elsewhere.test/aimval/lobby"));
    CHECK_FALSE(discord_url(url + "&redirect_uri=other", base));
    CHECK_FALSE(discord_url("https://example.test/" + url, base));
    CHECK(public_lobby(L"https://user@example.test/aimval/lobby").empty());
    const json options{{"avatars", {"Bolt"}}, {"banners", {"Moss"}}, {"titles", {"Scout"}},
                       {"badges", {"Focus"}}};
    json draft{{"avatar", "Bolt"}, {"banner", "Moss"}, {"title", "Scout"}, {"badges", {"Focus"}}};
    CHECK(valid_outfit(draft, options));
    draft["badges"].push_back("Focus");
    CHECK_FALSE(valid_outfit(draft, options));
    draft["badges"] = json::array();
    draft["title"] = "Other";
    CHECK_FALSE(valid_outfit(draft, options));
}

namespace {

json state(const char* code, json chat = nullptr)
{
    json response{{"code", code}, {"chatMax", 120}, {"players", json::array()}};
    if (!chat.is_null()) response["chat"] = std::move(chat);
    return response;
}

json line(int id, const char* name, const char* text, bool you = false)
{
    return {{"id", id}, {"name", name}, {"color", 3}, {"text", text}, {"you", you}};
}

} // namespace

TEST_CASE("Lobby chat takes new lines out of a party response and advances the cursor")
{
    LobbyChat chat;
    auto response = state("ABC234", json::array({line(1, "Jordan", "gl hf"),
                                                  line(2, "Player", "you too", true)}));
    const auto added = chat.absorb(response);
    CHECK(added.lines == 2);
    CHECK(added.others == 1);
    CHECK_FALSE(response.contains("chat"));
    CHECK(chat.cursor() == 2);
    CHECK(chat.supported());
    CHECK(chat.max_length() == 120);
    REQUIRE(chat.lines().size() == 2);
    CHECK(chat.lines()[0].name == "Jordan");
    CHECK(chat.lines()[0].color == 3);
    CHECK(chat.lines()[1].you);

    // A repeated or older line adds nothing; a newer one does.
    auto again = state("ABC234", json::array({line(2, "Player", "you too", true)}));
    CHECK(chat.absorb(again).lines == 0);
    auto next = state("ABC234", json::array({line(3, "Jordan", "ready?")}));
    CHECK(chat.absorb(next).others == 1);
    CHECK(chat.cursor() == 3);
    CHECK(chat.lines().size() == 3);
}

TEST_CASE("Lobby chat resets for another lobby and reports a service without chat")
{
    LobbyChat chat;
    auto first = state("ABC234", json::array({line(7, "Jordan", "hi")}));
    chat.absorb(first);
    CHECK(chat.cursor() == 7);

    auto other = state("ZZZ999", json::array({line(1, "Casey", "hello")}));
    const auto added = chat.absorb(other);
    CHECK(added.lines == 1);
    CHECK(chat.cursor() == 1);
    REQUIRE(chat.lines().size() == 1);
    CHECK(chat.lines()[0].name == "Casey");

    // An older lobby service sends no chatMax and no chat field.
    LobbyChat legacy;
    json plain{{"code", "ABC234"}, {"players", json::array()}};
    CHECK(legacy.absorb(plain).lines == 0);
    CHECK_FALSE(legacy.supported());

    // Malformed input is ignored.
    auto bad = state("ABC234", json::array({1, "x", json{{"id", "no"}}}));
    CHECK(legacy.absorb(bad).lines == 0);
    json not_object = json::array();
    CHECK(legacy.absorb(not_object).lines == 0);
}

TEST_CASE("Lobby chat keeps only the newest lines")
{
    LobbyChat chat;
    json lines = json::array();
    for (int id = 1; id <= int(LobbyChat::max_lines) + 5; ++id) lines.push_back(line(id, "A", "x"));
    auto response = state("ABC234", std::move(lines));
    chat.absorb(response);
    REQUIRE(chat.lines().size() == LobbyChat::max_lines);
    CHECK(chat.lines().front().id == 6);
    CHECK(chat.lines().back().id == int(LobbyChat::max_lines) + 5);
}
