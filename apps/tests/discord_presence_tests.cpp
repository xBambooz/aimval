#include <doctest/doctest.h>

#include "discord_presence.hpp"

#include <nlohmann/json.hpp>

using namespace aimval::discord;

TEST_CASE("Discord frames carry a little endian opcode and size")
{
    const auto frame = encode_frame(Opcode::handshake, handshake_payload("123"));
    REQUIRE(frame.size() > 8);
    CHECK(static_cast<unsigned char>(frame[0]) == 0);
    const auto body = frame.substr(8);
    CHECK(static_cast<unsigned char>(frame[4]) == body.size());
    CHECK(static_cast<unsigned char>(frame[5]) == 0);
    const auto json = nlohmann::json::parse(body);
    CHECK(json["v"] == 1);
    CHECK(json["client_id"] == "123");

    Opcode opcode{};
    std::string payload;
    CHECK(decode_frame(frame, opcode, payload) == frame.size());
    CHECK(opcode == Opcode::handshake);
    CHECK(payload == body);
    CHECK(decode_frame(std::string_view(frame).substr(0, frame.size() - 1), opcode, payload) == 0);
    CHECK(decode_frame("abc", opcode, payload) == 0);
}

TEST_CASE("Discord SET_ACTIVITY names the mode, the elapsed start and the logo")
{
    const auto activity = describe({Place::Kind::duel, "ascent"}, 1700000000);
    const auto json = nlohmann::json::parse(activity_payload(42, "7", activity));
    CHECK(json["cmd"] == "SET_ACTIVITY");
    CHECK(json["nonce"] == "7");
    CHECK(json["args"]["pid"] == 42);
    const auto& body = json["args"]["activity"];
    CHECK(body["details"] == "Duel on Ascent");
    CHECK(body["timestamps"]["start"] == 1700000000);
    CHECK(body["assets"]["large_image"] == "logo");
    CHECK(body["buttons"][0]["label"] == "Try AIMVAL");
    CHECK(body["buttons"][0]["url"] == "https://bambooz.dev/aimval");

    CHECK(describe({Place::Kind::menu, {}}, 0).details == "Main menu");
    CHECK(describe({Place::Kind::drill, "Gridshot"}, 0).details == "Drill: Gridshot");
    CHECK(describe({Place::Kind::arena, "haven"}, 0).details == "Arena on Haven");
    CHECK_FALSE(nlohmann::json::parse(activity_payload(1, "1", describe({Place::Kind::menu, {}}, 0)))["args"]["activity"].contains("timestamps"));
    CHECK_FALSE(nlohmann::json::parse(activity_payload(1, "2", std::nullopt))["args"].contains("activity"));
}

TEST_CASE("Discord duel state shows the score and opponent")
{
    Place duel{Place::Kind::duel, "bind"};
    duel.waiting = true;
    CHECK(describe(duel, 0).state == "Waiting for opponent");
    duel.waiting = false;
    duel.opponent = "Bot";
    CHECK(describe(duel, 0).state == "vs Bot");
    duel.score = std::pair{7u, 5u};
    CHECK(describe(duel, 0).state == "7 - 5 vs Bot");
    CHECK(nlohmann::json::parse(activity_payload(1, "3", describe(duel, 0)))["args"]["activity"]["state"] == "7 - 5 vs Bot");
    CHECK(describe({Place::Kind::drill, "Gridshot"}, 0).state.empty());
}

TEST_CASE("Discord presence stays silent without an Application ID")
{
    Presence presence{""};
    presence.set(describe({Place::Kind::menu, {}}, 0));
    CHECK(default_application_id == "1580635420859826340");
}
