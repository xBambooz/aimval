#include "../client/online_launch.hpp"
#include "../client/online_motion_ab.hpp"
#include "../client/duel_directory.hpp"

#include <doctest/doctest.h>
#include <string>

TEST_CASE("online_launch")
{
    aimval::OnlineLaunch args;
    CHECK(args.solo.bot == "iron");
    CHECK_FALSE(args.accepts(L"--join"));
    CHECK_THROWS(args.set(L"--solo-duel", L"--lobby"));
    CHECK_THROWS(args.set(L"--bot-rank", L"9"));
    CHECK_THROWS(args.set(L"--bot-rank", L"-1"));
    args.set(L"--weapon", L"phantom");
    CHECK_THROWS(args.validate());

    const auto* cli = L"http://127.0.0.1:7410/aimval/lobby";
    const auto* env = L"https://example.org/lobby";
    CHECK(aimval::lobby_url(args.lobby, nullptr) == L"https://bambooz.dev/aimval/lobby");
    CHECK(aimval::lobby_url(args.lobby, env) == env);
    args.set(L"--lobby", cli);
    args.set(L"--solo-duel", L"ascent");
    args.set(L"--bot-rank", L"7");
    CHECK_NOTHROW(args.validate());
    CHECK(args.solo.code.empty());
    CHECK(args.solo.map == "ascent");
    CHECK(args.solo.mode == "duels");
    CHECK(args.solo.bot == "immortal");
    CHECK(args.solo.weapon == "phantom");
    CHECK(aimval::lobby_url(args.lobby, env) == cli);

    aimval::OnlineLaunch smoke;
    CHECK_THROWS(smoke.set(L"--duel-smoke", L"other"));
    smoke.set(L"--duel-smoke", L"guest");
    CHECK_THROWS(smoke.validate());
    smoke.set(L"--lobby", env);
    CHECK_THROWS(smoke.validate());
    smoke.set(L"--lobby", cli);
    CHECK_NOTHROW(smoke.validate());

    using aimval::HostRoomRoute;
    using aimval::host_room_route;
    CHECK(host_room_route("duels", "lobby", false, false) == HostRoomRoute::duel_lobby);
    CHECK(host_room_route("duels", "", false, false) == HostRoomRoute::duel_lobby);
    CHECK(host_room_route("duels", "open", false, true) == HostRoomRoute::open_duels);
    for (const auto* format : {"lobby", "open"}) {
        CHECK(host_room_route("duels", format, true, false) == HostRoomRoute::quick_host);
        CHECK(host_room_route("deathmatch", format, false, false) == HostRoomRoute::deathmatch);
        CHECK(host_room_route("deathmatch", format, true, true) == HostRoomRoute::deathmatch);
        CHECK(host_room_route("solo", format, true, false) == HostRoomRoute::solo_official);
        CHECK(host_room_route("solo", format, false, true) == HostRoomRoute::solo_local);
    }

    using aimval::directory::code_from_invite;
    CHECK(code_from_invite("abc234") == "ABC234");
    CHECK(code_from_invite("aimval://join/ABC234") == "ABC234");
    CHECK(code_from_invite("aimval://join/ABC234/").empty());
    CHECK(code_from_invite("aimval://join/ABC234?other=1").empty());
}

TEST_CASE("online_motion_ab")
{
    using aimval::online_motion_ab::Profile;
    using aimval::online_motion_ab::parse;
    CHECK((parse("") == Profile{}));
    CHECK((parse("local_blend=0") == Profile{false, true, true}));
    CHECK((parse("remote_smoothing=0") == Profile{true, false, true}));
    CHECK((parse("adaptive_remote_buffer=0") == Profile{true, true, false}));
    CHECK((parse("local_blend=0, remote_smoothing=0, adaptive_remote_buffer=0") ==
           Profile{false, false, false}));
    CHECK((parse("unknown=0,local_blend=bad,remote_smoothing,adaptive_remote_buffer=2") ==
           Profile{}));
    CHECK((parse("local_blend=0,local_blend=bad,local_blend=1") == Profile{}));
    CHECK((parse(" , remote_smoothing = 0 , ,adaptive_remote_buffer=1,") ==
           Profile{true, false, true}));

    CHECK((parse("experimental_jitter_buffer=1") == Profile{true, true, true, true}));
    CHECK((parse("experimental_jitter_buffer=1,adaptive_remote_buffer=0") == Profile{true, true, false, true}));

    // Every combination is independent: no switch implicitly changes another.
    for (unsigned mask = 0; mask < 16; ++mask) {
        std::string spec = "local_blend=";
        spec += (mask & 1) ? '1' : '0';
        spec += ",remote_smoothing=";
        spec += (mask & 2) ? '1' : '0';
        spec += ",adaptive_remote_buffer=";
        spec += (mask & 4) ? '1' : '0';
        spec += ",experimental_jitter_buffer=";
        spec += (mask & 8) ? '1' : '0';
        CHECK((parse(spec) == Profile{bool(mask & 1), bool(mask & 2), bool(mask & 4), bool(mask & 8)}));
    }
}
