#include "../client/lobby_chat.hpp"
#include "../client/home_social.hpp"
#include "../client/match_chat_input.hpp"
#include "../client/match_chat_settings.hpp"
#include "../client/duel_account.hpp"
#include "../client/duel_directory.hpp"
#include "../client/account_profile.hpp"
#include "../client/ingame_hud.hpp"

#include <doctest/doctest.h>
#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace aimval;
using nlohmann::json;

TEST_CASE("Standings sorting retains real places and identifies the signed-in row by Discord ID")
{
    const nlohmann::json rows = nlohmann::json::array({
        {{"name", "Same name"}, {"discordId", "101"}, {"wins", 8}, {"hits", 0}, {"headshots", 0}},
        {{"name", "Same name"}, {"discordId", "102"}, {"wins", 4}, {"hits", 5}, {"headshots", 1}},
        {{"name", "Third"}, {"discordId", "103"}, {"wins", 2}, {"hits", 9}, {"headshots", 4}},
    });
    CHECK(aimval::standings_order(rows, "place", true) == std::vector<int>{2, 1, 0});
    CHECK(aimval::standings_order(rows, "wins", true) == std::vector<int>{0, 1, 2});
    CHECK(aimval::standings_order(rows, "headshots", true) == std::vector<int>{2, 1, 0});
    CHECK(aimval::standings_order(rows, "headshots", false) == std::vector<int>{1, 2, 0});
    CHECK_FALSE(aimval::is_own_standing(rows[0], "102"));
    CHECK(aimval::is_own_standing(rows[1], "102"));
    CHECK_FALSE(aimval::is_own_standing(rows[1], ""));
}

TEST_CASE("Supporter name gradients read legacy colors and loop with motion enabled")
{
    auto response = json::parse(R"({"chatNameStyles":{"fan":[16751004,16761235,16772508],"bad":[16751004,0,16772508]}})");
    auto styles = read_name_gradients(response, "chatNameStyles", "chatNameMotion");
    REQUIRE(styles.size() == 1);
    CHECK_FALSE(styles.at("fan").animated);
    response["chatNameMotion"] = {{"fan", {{"speed", 125}, {"scale", 75}, {"direction", "right"}}}};
    styles = read_name_gradients(response, "chatNameStyles", "chatNameMotion");
    const auto& style = styles.at("fan");
    REQUIRE(style.animated);
    const float width = 100.f / style.motion.scale;
    const auto sample = [&](double t) { return moving_gradient_position(.41f, width, name_gradient_phase(style, t)); };
    CHECK(sample(0.) == doctest::Approx(sample(4.8)));
    CHECK(sample(4.7999) == doctest::Approx(sample(4.8001)).epsilon(.001));
    CHECK(sample(0.) != doctest::Approx(sample(1.)));
    CHECK(moving_gradient_position(.25f, width, 2.0 + .01) ==
          doctest::Approx(moving_gradient_position(.25f, width, .01)));
    for (int i = 0; i < 100; ++i) CHECK(readable_chat_color(gradient_rgb(style, sample(i * .1))));
    response["chatNameMotion"]["fan"]["speed"] = 0;
    CHECK_FALSE(read_name_gradients(response, "chatNameStyles", "chatNameMotion").at("fan").animated);
}

TEST_CASE("Match chat scroll stays on the same scoped line as new messages arrive")
{
    MatchChatHistoryScroll scroll;
    std::vector<MatchChatHistoryKey> lines{{1, false}, {1, true}, {2, false}, {2, true}};
    const auto end = [&] {
        return scroll.end(lines.size(), [&](std::size_t i) { return lines[i]; });
    };
    CHECK(end() == 4);
    scroll.wheel(60);
    CHECK(end() == 4);
    scroll.wheel(60);
    CHECK(end() == 3);
    lines.push_back({3, true});
    CHECK(end() == 3);
    lines.erase(lines.begin(), lines.begin() + 3);
    CHECK(end() == 1);
    scroll.wheel(-240);
    CHECK(end() == 2);
    lines.push_back({4, true});
    CHECK(end() == 3);
}

TEST_CASE("Match chat opens local on Enter and global on Shift+Enter")
{
    CHECK(match_chat_key(WM_KEYDOWN, VK_RETURN, 0, false, true, false, true) == MatchChatKey::open_match);
    CHECK(match_chat_key(WM_KEYDOWN, VK_RETURN, 0, false, true, true, true) == MatchChatKey::open_global);
    CHECK(match_chat_key(WM_KEYDOWN, VK_RETURN, 0, false, true, false, false) == MatchChatKey::none);
    CHECK(match_chat_key(WM_KEYDOWN, VK_RETURN, 0, false, true, true, false) == MatchChatKey::open_global);
    CHECK(match_chat_key(WM_KEYDOWN, VK_RETURN, 0, false, false, true, true) == MatchChatKey::none);
    CHECK(match_chat_key(WM_CHAR, '\r', 0, true, false, false, true) == MatchChatKey::none);
    CHECK(match_chat_key(WM_KEYDOWN, VK_RETURN, 1L << 30, true, true, true, true) == MatchChatKey::none);
    CHECK(match_chat_key(WM_KEYUP, VK_RETURN, 0, true, false, false, true) == MatchChatKey::none);
    CHECK(match_chat_key(WM_KEYDOWN, 'W', 0, true, false, false, true) == MatchChatKey::none);
    std::string text;
    char16_t surrogate{};
    type_chat_unit(text, surrogate, '\r', 500);
    type_chat_unit(text, surrogate, 'w', 500);
    CHECK(text == "w");
    CHECK(match_chat_key(WM_KEYDOWN, VK_RETURN, 0, true, true, false, true) == MatchChatKey::send);
    CHECK(match_chat_key(WM_KEYDOWN, VK_RETURN, 0, true, true, true, true) == MatchChatKey::send);
    CHECK(match_chat_key(WM_KEYDOWN, VK_ESCAPE, 0, true, false, false, true) == MatchChatKey::cancel);
}

TEST_CASE("Match chat wraps drafts and history including a full unbroken message")
{
    ImFontAtlas atlas;
    auto* font = atlas.AddFontDefault();
    REQUIRE(atlas.Build());
    constexpr float size = 15.f, width = 180.f;
    SUBCASE("Draft wrapping preserves every caret position")
    {
        const auto draft = "[Match]  " + std::string(480, 'w') + "  spaces stay here ";
        const auto rows = wrap_chat_text(*font, size, width, draft, false);
        REQUIRE(rows.size() > 2);
        CHECK(rows.front().starts_with("[Match]"));
        std::string message;
        for (auto row : rows) {
            CHECK(font->CalcTextSizeA(size, FLT_MAX, 0.f, row.data(), row.data() + row.size()).x <= width + 1.f);
            message += row;
        }
        CHECK(message == draft);
    }
    SUBCASE("History keeps complete Unicode code points and wraps at spaces")
    {
        std::string message = "[Global] Player: ";
        for (int i = 0; i < 35; ++i) message += "\xE2\x98\x85word ";
        const auto rows = wrap_chat_text(*font, size, width, message);
        REQUIRE(rows.size() > 2);
        std::size_t stars = 0;
        for (auto row : rows) {
            CHECK(font->CalcTextSizeA(size, FLT_MAX, 0.f, row.data(), row.data() + row.size()).x <= width + 1.f);
            CHECK((static_cast<unsigned char>(row.front()) & 0xC0) != 0x80);
            stars += std::ranges::count(row, '\xE2');
            CHECK(std::ranges::count(row, '\xE2') == std::ranges::count(row, '\x85'));
        }
        CHECK(stars == 35);
    }
}

TEST_CASE("Match chat editing keeps UTF-8 boundaries when moving, inserting and deleting")
{
    MatchChatEditor editor;
    for (char c : std::string_view("first ")) editor.type(c);
    editor.type(0xD83D);
    editor.type(0xDE00);
    editor.type(' ');
    for (char c : std::string_view("last")) editor.type(c);

    editor.edit(VK_HOME, false);
    CHECK(editor.caret == 0);
    editor.edit(VK_RIGHT, true);
    CHECK(editor.caret == 6);
    editor.edit(VK_RIGHT, false);
    CHECK(editor.caret == 10);
    editor.edit(VK_LEFT, false);
    CHECK(editor.caret == 6);
    editor.type(0xE9);
    CHECK(editor.caret == 8);
    editor.edit(VK_DELETE, false);
    CHECK(editor.text == "first \xC3\xA9 last");
    editor.edit(VK_BACK, false);
    editor.type(VK_BACK);
    CHECK(editor.text == "first  last");
    editor.edit(VK_END, false);
    CHECK(editor.caret == editor.text.size());
    editor.edit(VK_BACK, true);
    CHECK(editor.text == "first  ");
    editor.edit(VK_LEFT, true);
    CHECK(editor.caret == 0);
    editor.edit(VK_DELETE, true);
    CHECK(editor.text.empty());

    for (char c : std::string_view("one two three")) editor.type(c);
    editor.edit(VK_LEFT, true);
    editor.edit(VK_LEFT, true);
    editor.edit(VK_DELETE, true);
    CHECK(editor.text == "one three");
    CHECK(editor.caret == 4);
}

TEST_CASE("In-game chat options wrap choices and clamp numeric values")
{
    ChatSettings settings;
    const auto get = [&](std::string_view key) -> const ChatOption& {
        const auto option = std::ranges::find_if(chat_options, [&](const auto& item) { return item.key == key; });
        REQUIRE(option != chat_options.end());
        return *option;
    };
    step_chat_option(settings, get("showGlobal"), 1);
    CHECK(settings.show_global == 0);
    step_chat_option(settings, get("showGlobal"), -1);
    CHECK(settings.show_global == 1);
    step_chat_option(settings, get("seconds"), 1);
    CHECK(settings.seconds == 20);
    settings.volume = 100;
    step_chat_option(settings, get("volume"), 1);
    CHECK(settings.volume == 100);
    CHECK(chat_option_text(get("focus"), 2) == "All chat");
    step_chat_option(settings, get("animateNames"), 1);
    CHECK(settings.animate_names == 0);
    CHECK(settings.name_colors == 1);
    step_chat_option(settings, get("nameColors"), 1);
    CHECK(settings.name_colors == 0);
    CHECK(settings.animate_names == 0);
}

TEST_CASE("Deathmatch directory keeps the mode, rotation and real capacity")
{
    json dm{{"code", "DMATCH"}, {"map", "ascent"}, {"name", "NA East Deathmatch"},
            {"mode", "deathmatch"}, {"count", 23}, {"capacity", 24}, {"secondsLeft", 123}};
    auto bad = dm;
    bad["count"] = 25;
    const auto rows = directory::rooms(json::array({bad, dm}));
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].at("mode") == "deathmatch");
    CHECK(rows[0].at("capacity") == 24);
    CHECK(rows[0].at("secondsLeft") == 123);
    CHECK(directory::unavailable(rows[0]).empty());
    dm["count"] = 24;
    CHECK(directory::unavailable(directory::rooms(json::array({dm})).at(0)) == "Full");
    dm["capacity"] = 25;
    CHECK(directory::rooms(json::array({dm})).empty());
    dm["count"] = 7;
    dm["mode"] = "duelpool";
    dm["code"] = "ABC234";
    dm["capacity"] = 16;
    const auto hosted = directory::rooms(json::array({dm}));
    REQUIRE(hosted.size() == 1);
    CHECK(hosted.front().at("mode") == "duelpool");
    CHECK(hosted.front().at("capacity") == 16);
}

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
    reply["gameUdpVersion"] = 42;
    CHECK_FALSE(directory::status(reply.dump()));
    reply["previousGameUdpVersion"] = std::string(av::net::gameUdpVersion);
    CHECK(directory::status(reply.dump()));
    reply.erase("tick");
    CHECK_FALSE(directory::status(reply.dump()));
    CHECK_FALSE(directory::status("garbage"));
}

TEST_CASE("Server sorting keeps unknown values last in both directions")
{
    const json close{{"ping", 20}, {"count", 1}}, distant{{"ping", 90}, {"count", 4}}, unknown{{"ping", -1}};
    CHECK(directory::before(close, distant, "ping", false));
    CHECK(directory::before(distant, close, "count", true));
    CHECK(directory::before(distant, unknown, "ping", false));
    CHECK(directory::before(close, unknown, "ping", true));
    CHECK_FALSE(directory::before(unknown, close, "count", true));
}

TEST_CASE("Duel directory accepts only valid open Quick Host listings")
{
    const std::string code = "Abcdefghijklmnopqrst-_Z1";
    json quick{{"code", code}, {"name", "Host"}, {"map", "ascent"}, {"quickHost", true},
               {"count", 1}, {"capacity", 2}, {"address", "example.org"}, {"port", 1234}};
    quick["country"] = "DE";
    quick["ping"] = 23;
    auto invalid = quick;
    invalid["code"] = "Abcdefghijklmnopqrst'_Z1";
    auto full = quick;
    full["count"] = full["capacity"] = 8;
    auto oversized = quick;
    oversized["capacity"] = 9;
    auto empty = quick;
    empty["count"] = 0;
    auto midgame = quick;
    midgame["code"] = "Bbcdefghijklmnopqrst-_Z1";
    midgame["count"] = 7;
    midgame["country"] = "127.0.0.1";
    midgame["capacity"] = 8;
    const auto rows = directory::rooms(json::array({invalid, full, oversized, empty, quick, quick, midgame}));
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].at("code") == code);
    CHECK(rows[0].at("count") == 1);
    CHECK(rows[0].at("capacity") == 2);
    CHECK_FALSE(rows[0].contains("address"));
    CHECK_FALSE(rows[0].contains("port"));
    CHECK(rows[0].at("country") == "DE");
    CHECK(directory::ping_text(rows[0], "Unknown") == "Unknown");
    CHECK_FALSE(rows[1].contains("country"));
    CHECK(rows[1].at("code") == midgame.at("code"));
    CHECK(rows[1].at("count") == 7);
    CHECK(rows[1].at("capacity") == 8);
    CHECK(directory::unavailable(rows[1]).empty());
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

TEST_CASE("Match chat colors use a stable readable ID fallback and a validated wire override")
{
    constexpr std::string_view first = "11111111-2222-3333-4444-555555555555";
    constexpr std::string_view second = "11111111-2222-3333-4444-555555555556";
    const auto expected = default_chat_color(first);
    CHECK(readable_chat_color(expected));
    CHECK(expected != default_chat_color(second));
    auto legacy = line(1, "Name", "Hello");
    legacy["sender"] = first;
    auto custom = legacy;
    custom["id"] = 2;
    custom["nameRgb"] = chat_swatches[0];
    auto malformed = legacy;
    malformed["id"] = 3;
    malformed["nameRgb"] = 0x262624;
    auto response = state("ABC234", json::array({legacy, custom, malformed}));
    LobbyChat chat;
    REQUIRE(chat.absorb(response).lines == 3);
    CHECK(chat.lines()[0].name_rgb == expected);
    CHECK(chat.lines()[1].name_rgb == chat_swatches[0]);
    CHECK(chat.lines()[2].name_rgb == expected);
    CHECK(chat.lines()[0].color == chat.lines()[1].color);
}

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

TEST_CASE("Lobby chat rejects oversized ids before they can skip later messages")
{
    LobbyChat chat;
    auto response = state("ABC234", json::array({json{{"id", 4294967300ULL}},
        json{{"id", -4294967293LL}}, line(1, "Jordan", "hello")}));
    response["chatMax"] = 4294967796ULL;
    CHECK(chat.absorb(response).lines == 1);
    CHECK(chat.cursor() == 1);
    CHECK_FALSE(chat.supported());
}

TEST_CASE("Lobby chat only pairs adjacent UTF-16 surrogates")
{
    for (const auto unit : {65, 8, 13}) {
        std::string text;
        char16_t pending{};
        type_chat_unit(text, pending, 0xD83D, 120);
        type_chat_unit(text, pending, unit, 120);
        type_chat_unit(text, pending, 0xDE00, 120);
        CHECK(text == (unit == 65 ? "A" : ""));
    }
}

TEST_CASE("Lobby chat typing encodes UTF-8, erases code points and stops at the limit")
{
    std::string text;
    char16_t pending{};
    for (const std::uintptr_t unit : {std::uintptr_t{'h'}, std::uintptr_t{0xE9}, std::uintptr_t{0x20AC},
                                      std::uintptr_t{0xD83D}, std::uintptr_t{0xDE00}, std::uintptr_t{13}})
        type_chat_unit(text, pending, unit, 120);
    CHECK(text == "h\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
    type_chat_unit(text, pending, 8, 120);
    CHECK(text == "h\xC3\xA9\xE2\x82\xAC");
    type_chat_unit(text, pending, 8, 120);
    type_chat_unit(text, pending, 8, 120);
    CHECK(text == "h");
    type_chat_unit(text, pending, 'i', 2);
    type_chat_unit(text, pending, '!', 2);
    CHECK(text == "hi");
}

TEST_CASE("Scoreboard actions use room identities and reject ambiguous or self targets")
{
    json roster{{"players", json::array({
        json{{"session", "5"}, {"seat", 0}, {"self", true}, {"id", "own"}},
        json{{"session", "9007199254740993"}, {"seat", 1}, {"self", false}, {"id", "other"}}
    })}};
    CHECK(moderation_target(roster, 9007199254740993ULL, -1) == "other");
    CHECK(moderation_target(roster, 5, -1).empty());
    CHECK(moderation_target(roster, 99, -1).empty());
    CHECK(moderation_target(roster, 9007199254740993ULL, 1) == "other");
    CHECK(moderation_target(roster, 9007199254740993ULL, 0).empty());
    CHECK(moderation_target(roster, 99, 1).empty());
    roster["players"].push_back(json{{"session", "9007199254740993"}, {"seat", 1},
        {"self", false}, {"id", "new"}});
    CHECK(moderation_target(roster, 9007199254740993ULL, 1).empty());
    CHECK_FALSE(moderation_staff(roster));
    for (const auto role : {"admin", "moderator", "owner"}) {
        roster["role"] = role;
        CHECK(moderation_staff(roster));
    }
    roster["role"] = "player";
    CHECK_FALSE(moderation_staff(roster));
}

TEST_CASE("Local chat mute hides only that sender and still advances the cursor")
{
    LobbyChat chat;
    json response{{"code", "ABC"}, {"chat", json::array({
        json{{"id", 1}, {"name", "Same"}, {"sender", "one"}},
        json{{"id", 2}, {"name", "Same"}, {"sender", "two"}}
    })}};
    chat.absorb(response);
    chat.toggle_mute("one");
    REQUIRE(chat.lines().size() == 1);
    CHECK(chat.lines().front().sender == "two");
    response["chat"] = json::array({json{{"id", 3}, {"sender", "one"}}});
    CHECK(chat.absorb(response).others == 0);
    CHECK(chat.cursor() == 3);
    chat.toggle_mute("one");
    response["chat"] = json::array({json{{"id", 4}, {"sender", "one"}}});
    CHECK(chat.absorb(response).others == 1);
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

TEST_CASE("Account token store encrypts with DPAPI and never writes plain tokens")
{
    const auto root = std::filesystem::temp_directory_path() /
        ("aimval-account-token-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ignored;
    std::filesystem::create_directories(root);
    const auto path = aimval::account_token_path(root);
    const std::string token = "0123456789abcdef0123456789abcdef0123456789abcdef";
    REQUIRE(aimval::TokenStore::save(path, token));
    const auto loaded = aimval::TokenStore::load(path);
    CHECK(loaded == token);
    {
        std::ifstream raw(path, std::ios::binary);
        const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(raw)),
                                               std::istreambuf_iterator<char>());
        REQUIRE(bytes.size() > token.size());
        CHECK(std::search(bytes.begin(), bytes.end(), token.begin(), token.end()) == bytes.end());
    }
    {
        std::ofstream corrupt(path, std::ios::binary | std::ios::trunc);
        corrupt << "not a dpapi blob";
    }
    CHECK(aimval::TokenStore::load(path).empty());
    CHECK(aimval::TokenStore::remove(path));
    CHECK(aimval::TokenStore::load(path).empty());
    std::filesystem::remove_all(root, ignored);
}

TEST_CASE("Account profile persists overrides and resolves the displayed identity")
{
    const auto root = std::filesystem::temp_directory_path() /
        ("aimval-account-profile-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ignored;
    std::filesystem::create_directories(root);
    aimval::AccountProfile profile;
    CHECK_FALSE(profile.signed_in);
    CHECK(profile.effective_name() == "Player");
    profile.apply_lobby_profile({
        {"id", "0123456789abcdef01234567"}, {"discordId", "123456789012345678"},
        {"username", "ryan"}, {"globalName", "Ryan"}, {"discordAvatar", "abc_123"},
        {"name", "Ryan"}});
    CHECK(profile.signed_in);
    CHECK(profile.discord_id == "123456789012345678");
    CHECK(profile.effective_name() == "Ryan");
    CHECK(profile.initials() == "R");
    profile.display_name_override = "  Aim God  ";
    profile.avatar_file = "avatar.png";
    profile.first_launch_seen = true;
    profile.normalize();
    CHECK(profile.effective_name() == "Aim God");
    REQUIRE(aimval::save_account_profile(root, profile));
    auto loaded = aimval::load_account_profile(root);
    CHECK(loaded.signed_in);
    CHECK(loaded.username == "ryan");
    CHECK(loaded.global_name == "Ryan");
    CHECK(loaded.discord_avatar == "abc_123");
    CHECK(loaded.display_name_override == "Aim God");
    CHECK(loaded.avatar_file == "avatar.png");
    CHECK(loaded.first_launch_seen);
    CHECK(loaded.effective_name() == "Aim God");
    std::ifstream raw(aimval::account_profile_path(root), std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(raw)),
                           std::istreambuf_iterator<char>());
    CHECK(text.find("token") == std::string::npos);
    loaded.sign_out();
    CHECK_FALSE(loaded.signed_in);
    CHECK(loaded.effective_name() == "Aim God");
    CHECK(aimval::valid_account_display_name("Player One"));
    CHECK_FALSE(aimval::valid_account_display_name("   "));
    CHECK_FALSE(aimval::valid_account_display_name("1234567890123456789012345"));
    CHECK_FALSE(aimval::valid_account_display_name(std::string("bad\x01name")));
    std::filesystem::remove_all(root, ignored);
}

TEST_CASE("Home presence distinguishes real zero from missing or invalid counts")
{
    CHECK(home_social::players_online(json{{"players", 0}}) == 0);
    CHECK(home_social::players_online(json{{"players", 42u}}) == 42);
    CHECK_FALSE(home_social::players_online(nullptr));
    CHECK_FALSE(home_social::players_online(json{{"count", 13}}));
    CHECK_FALSE(home_social::players_online(json{{"players", -1}}));
    CHECK_FALSE(home_social::players_online(json{{"players", 2.5}}));
    CHECK_FALSE(home_social::players_online(json{{"players", "13"}}));
}

TEST_CASE("Home global chat ignores backfill, duplicates and its own messages for unread")
{
    home_social::GlobalFeed feed;
    auto receive = [&](const char* stream, int id, bool you = false) {
        json reply = {{"code", stream}, {"chatMax", 500}, {"chat", json::array({
            {{"id", id}, {"name", "Player"}, {"text", "<Hi>"}, {"you", you}}})}};
        feed.absorb(reply);
    };
    receive("first", 7);
    CHECK(feed.available);
    CHECK(feed.chat().cursor() == 7);
    CHECK(feed.unread() == 0);
    receive("first", 8);
    receive("first", 8);
    receive("first", 9, true);
    CHECK(feed.unread() == 1);
    feed.set_open(true);
    CHECK(feed.unread() == 0);
    receive("first", 10);
    CHECK(feed.unread() == 0);
    feed.set_open(false);
    receive("first", 11);
    CHECK(feed.unread() == 1);
    receive("restart", 1);
    CHECK(feed.unread() == 0);
    REQUIRE(feed.chat().lines().size() == 1);
    CHECK(feed.chat().lines().front().text == "<Hi>");
    receive("restart", 2);
    CHECK(feed.unread() == 1);
    json empty_restart = {{"code", "empty"}, {"chatMax", 500}};
    feed.absorb(empty_restart);
    CHECK(feed.unread() == 0);
    json invalid = {{"chatMax", 500}};
    feed.absorb(invalid);
    CHECK_FALSE(feed.available);
}

TEST_CASE("Home chat excludes hidden channels and blocked lines from unread and sound")
{
    home_social::GlobalFeed feed;
    ChatSettings settings;
    const auto receive = [&](int id, const char* sender) {
        json reply = {{"code", "lobby"}, {"chatMax", 500}, {"chat", json::array({
            {{"id", id}, {"sender", sender}, {"name", "Player"}, {"text", "Hello"}}})}};
        feed.absorb(reply, settings);
        return feed.chat().lines().back();
    };
    receive(1, "a");
    settings.show_global = 0;
    const auto line = receive(2, "b");
    CHECK(feed.unread() == 0);
    CHECK(chat_visibility(settings, MatchChatScope::global, line, true, false, false) == ChatVisibility::hidden);
    CHECK_FALSE(chat_notify(settings, MatchChatScope::global, line, "Me", false, false, false));
    CHECK(chat_notify(settings, MatchChatScope::private_chat, line, "Me", false, false, false));
    settings.show_global = 1;
    settings.blocked.push_back({"b", "Player"});
    receive(3, "b");
    CHECK(feed.unread() == 0);
    receive(4, "a");
    CHECK(feed.unread() == 1);
    settings.sound_private = 0;
    CHECK_FALSE(chat_notify(settings, MatchChatScope::private_chat, line, "Me", false, false, false));
}

TEST_CASE("Home chat uses the Discord label and resolves quoted private commands")
{
    LobbyChatLine line;
    line.name = "[Discord] Nova <3";
    line.text = "<hello>&";
    line.source = "discord";
    CHECK(home_social::channel_label(MatchChatScope::global, line) == "Discord");
    CHECK(chat_display_name(line) == "Nova <3");
    CHECK(line.text == "<hello>&");

    const std::vector<ChatPerson> people{{"cedar", "Cedar Grove", true}};
    MatchChatMessage message{MatchChatScope::global, "/w \"Cedar Grove\" Hello"};
    message.draft = message.text;
    message.draft_scope = message.scope;
    CHECK(resolve_private_chat(message, parse_chat_command(message.text), true, people, {}, {}).empty());
    CHECK(message.target == "cedar");
    CHECK(message.text == "Hello");
    CHECK(message.scope == MatchChatScope::private_chat);
    CHECK(message.draft == "/w \"Cedar Grove\" Hello");
    CHECK(message.draft_scope == MatchChatScope::global);

    message.text = "/r Welcome";
    CHECK(resolve_private_chat(message, parse_chat_command(message.text), true, people, {}, "lumen").empty());
    CHECK(message.target == "lumen");
    CHECK(message.text == "Welcome");
}

TEST_CASE("Home composer trims empty drafts and limits Unicode code points")
{
    CHECK(home_social::prepare_message("  Hey there \t", 9) == "Hey there");
    CHECK(home_social::prepare_message(" \r\t\n", 500).empty());
    CHECK(home_social::prepare_message("abc", 2).empty());
    CHECK(home_social::prepare_message("abc", 0).empty());
    const auto face = std::string("\xf0\x9f\x99\x82");
    CHECK(home_social::prepare_message(face, 1) == face);
    CHECK(home_social::prepare_message(face + "a", 1).empty());
}

TEST_CASE("In-game chat commands distinguish private messages from mod commands")
{
    using Kind = ChatCommandKind;
    const auto whisper = parse_chat_command(" /w \"Miles Chen\" !plain text ");
    CHECK(whisper.kind == Kind::whisper);
    CHECK(whisper.target == "Miles Chen");
    CHECK(whisper.text == "!plain text");
    CHECK(parse_chat_command("/msg Aria hello").target == "Aria");
    CHECK(parse_chat_command("/msg \"unfinished").target.empty());
    CHECK(parse_chat_command("/r hello").kind == Kind::reply);
    CHECK(parse_chat_command("/g hello").text == "hello");
    CHECK(parse_chat_command("/m").kind == Kind::match);
    CHECK(parse_chat_command("/help").kind == Kind::help);
    CHECK(parse_chat_command("/mod action").kind == Kind::unknown);
    CHECK(parse_chat_command("!status").kind == Kind::text);
}

TEST_CASE("In-game chat applies channel, focus, filter and quiet rules to history and sound")
{
    ChatSettings settings;
    LobbyChatLine line;
    line.sender = "aria";
    line.text = "Jordan, good game";
    constexpr auto global = MatchChatScope::global;
    CHECK(chat_contains(line.text, "jordan", true));
    CHECK_FALSE(chat_contains("Jordanna", "Jordan", true));
    CHECK(chat_contains("Hi \xC3\x89lodie", "\xC3\xA9lodie", true));
    CHECK_FALSE(chat_contains("M\xC3\x89lodie", "\xC3\xA9lodie", true));
    CHECK(chat_notify(settings, global, line, "Jordan", false, false, false));
    CHECK_FALSE(chat_notify(settings, global, line, "Jordan", true, false, false));
    CHECK_FALSE(chat_notify(settings, global, line, "Jordan", false, false, true));
    settings.sound_global = 0;
    CHECK(chat_notify(settings, global, line, "Jordan", false, false, false));
    CHECK_FALSE(chat_notify(settings, global, line, "Aria", false, false, false));
    settings.focus = 1;
    CHECK(chat_visibility(settings, global, line, true, true, false) == ChatVisibility::hidden);
    CHECK(chat_visibility(settings, MatchChatScope::match, line, true, true, false) == ChatVisibility::normal);
    settings.filters = {"GOOD GAME"};
    CHECK(chat_visibility(settings, global, line, true, false, false) == ChatVisibility::filtered);
    CHECK_FALSE(chat_notify(settings, global, line, "Jordan", false, false, false));
    settings.filter_mode = 1;
    CHECK(chat_visibility(settings, global, line, true, false, false) == ChatVisibility::hidden);
    settings.blocked.push_back({"aria", "Aria"});
    settings.hide_all = 1;
    line.warning = true;
    CHECK(chat_visibility(settings, global, line, false, true, true) == ChatVisibility::normal);
    settings.sound = 0;
    CHECK_FALSE(chat_notify(settings, global, line, "Jordan", false, false, false));
}

TEST_CASE("In-game chat preserves server links and labels relayed Discord authors once")
{
    LobbyChat chat;
    json first{{"code", "GLOBAL"}, {"chatMax", 500}, {"chat", json::array({
        {{"id", 1}, {"name", "[Discord] Lena"}, {"sender", "discord-lena"}, {"source", "discord"},
         {"text", "Good games"}, {"age", 2500}},
        {{"id", 2}, {"name", "Aria"}, {"text", "Join [DM Sunset 2/24]"},
         {"server", {{"code", "ABC123"}, {"label", "[DM Sunset 2/24]"}}}},
        {{"id", 3}, {"name", "Miles"}, {"text", "[DM Sunset 2/24]"}}})}};
    CHECK(chat.absorb(first).history);
    REQUIRE(chat.lines().size() == 3);
    CHECK(chat.lines()[0].source == "discord");
    CHECK(chat_display_name(chat.lines()[0]) == "Lena");
    CHECK(chat.lines()[0].at < chat.lines()[1].at);
    CHECK(chat.lines()[1].server_code == "ABC123");
    CHECK(chat.lines()[2].server_code.empty());
    CHECK(chat_server_label_position("Join [DM Sunset 2/24]", "[DM Sunset 2/24]", "ABC123") == 5);
    CHECK(chat_server_label_position("[DM Sunset 2/24]", "[DM Sunset 2/24]", "") == std::string_view::npos);
    CHECK(chat_server_label_position("[DM Sunset 2/24] [DM Sunset 2/24]", "[DM Sunset 2/24]", "ABC123") ==
          std::string_view::npos);
    chat.disconnected();
    json reconnect{{"code", "GLOBAL"}, {"chat", json::array({{{"id", 4}, {"name", "Aria"}}})}};
    CHECK(chat.absorb(reconnect).history);
    CHECK(chat.cursor() == 4);

    LobbyChat empty_match;
    json ready{{"chatMax", 500}};
    CHECK(empty_match.absorb(ready).lines == 0);
    auto first_live = state("ABC234", json::array({line(1, "Aria", "hi")}));
    CHECK_FALSE(empty_match.absorb(first_live).history);
}

TEST_CASE("In-game chat server links require a joinable different server and confirm while playing")
{
    ChatLiveServer server{"ABC123", "[DM Sunset 2/24]", false, true};
    CHECK(chat_join_decision(nullptr, {}, false, false) == ChatJoin::closed);
    CHECK(chat_join_decision(&server, "ABC123", true, true) == ChatJoin::current);
    CHECK(chat_join_decision(&server, {}, false, false) == ChatJoin::join);
    CHECK(chat_join_decision(&server, "ZZZ123", true, false) == ChatJoin::confirm);
    CHECK(chat_join_decision(&server, "ZZZ123", true, true) == ChatJoin::join);
    server.joinable = false;
    CHECK(chat_join_decision(&server, {}, false, true) == ChatJoin::full);
    server.closed = true;
    CHECK(chat_join_decision(&server, {}, false, true) == ChatJoin::closed);
    MatchChatEditor editor;
    editor.replace("Old draft");
    editor.edit('A', true);
    editor.type('g');
    CHECK(editor.text == "g");
    editor.edit('A', true);
    editor.edit(VK_DELETE, false);
    CHECK(editor.text.empty());
}


TEST_CASE("In-game chat folds repeated messages from the same sender and channel")
{
    ChatHudLine first{"Aria", "Good game", 0, 8.f, false, MatchChatScope::global, {1, true}};
    first.sender = "aria";
    auto repeat = first;
    repeat.age = 5.f;
    repeat.history_key.id = 2;
    auto other_channel = repeat;
    other_channel.scope = MatchChatScope::match;
    auto other_player = repeat;
    other_player.sender = "miles";
    std::vector lines{first, repeat, other_channel, other_player};
    fold_chat_lines(lines, 5);
    REQUIRE(lines.size() == 3);
    CHECK(lines[0].repeats == 2);
    CHECK(lines[0].history_key.id == 1);
    CHECK(lines[0].age == 5.f);
    CHECK(lines[1].scope == MatchChatScope::match);
    CHECK(lines[2].sender == "miles");
}


TEST_CASE("In-game chat keeps the history until the room session ends")
{
    using Session = std::pair<std::array<char, 16>, std::uint64_t>;
    const Session playing{{'a'}, 1};
    CHECK_FALSE(chat_session_ended(playing, playing, true));
    CHECK_FALSE(chat_session_ended(playing, Session{{'a'}, 2}, true));
    CHECK(chat_session_ended(playing, Session{{'b'}, 2}, true));
    CHECK(chat_session_ended(playing, Session{}, false));
    CHECK_FALSE(chat_session_ended(Session{}, Session{}, false));
}

TEST_CASE("lobby chat sends moderator commands past the mod host")
{
    using aimval::ChatCommandKind;
    CHECK_FALSE(aimval::chat_mod_host_command(ChatCommandKind::text, "!MAP ascent"));
    CHECK(aimval::chat_mod_host_command(ChatCommandKind::text, "!headshot"));
    CHECK(aimval::chat_mod_host_command(ChatCommandKind::text, "!mapvote"));
    CHECK(aimval::chat_mod_host_command(ChatCommandKind::unknown, "/night"));
    CHECK_FALSE(aimval::chat_mod_host_command(ChatCommandKind::text, "hello"));
}
