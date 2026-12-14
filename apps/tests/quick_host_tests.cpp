#include "../client/online_session.hpp"

#include "av/core/json.hpp"
#include "av/net/lobby_protocol.hpp"
#include "av/net/transport.hpp"

#include <chrono>
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <windows.h>

namespace {

struct TempRoot {
    std::filesystem::path path;
    explicit TempRoot(std::string_view name)
        : path(std::filesystem::path(AV_TEST_SCRATCH) / name)
    {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path / "data/duels");
        std::filesystem::create_directories(path / "data/rulesets");
        const auto src_rulesets = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
        std::filesystem::copy(src_rulesets, path / "data/rulesets",
                              std::filesystem::copy_options::recursive |
                              std::filesystem::copy_options::overwrite_existing);
    }
    ~TempRoot()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

struct LobbyFixtureProcess {
    HANDLE process{nullptr};
    HANDLE read_pipe{nullptr};
    std::string url;

    explicit LobbyFixtureProcess(const std::filesystem::path& scratch)
    {
        const auto script = scratch / "quick_lobby_fixture.mjs";
        const auto lobby_mjs = (std::filesystem::path(AV_TEST_SOURCE_ROOT) / "services/lobby/lobby.mjs")
                                   .generic_string();
        {
            std::ofstream out(script, std::ios::binary);
            out << "import { createSocket } from 'node:dgram';\n"
                << "import { once } from 'node:events';\n"
                << "import { createLobby } from 'file:///" << lobby_mjs << "';\n"
                << "const udp = createSocket('udp4');\n"
                << "udp.on('message', (msg, rinfo) => {\n"
                << "  const reply = JSON.stringify({ gameUdpVersion: '" << av::net::gameUdpVersion
                << "', adminProtocolVersion: '" << av::net::adminProtocolVersion << "' });\n"
                << "  udp.send(reply, rinfo.port, rinfo.address);\n"
                << "});\n"
                << "udp.bind(0, '127.0.0.1');\n"
                << "await once(udp, 'listening');\n"
                << "const lobby = createLobby({\n"
                << "  discord: {},\n"
                << "  secret: 'quick-host-doctest-secret-at-least-32-bytes',\n"
                << "  address: '127.0.0.1',\n"
                << "  gamePort: udp.address().port,\n"
                << "  quickHost: { iceServers: [] }\n"
                << "});\n"
                << "lobby.listen(0);\n"
                << "await once(lobby.server, 'listening');\n"
                << "console.log('http://127.0.0.1:' + lobby.server.address().port + '/aimval/lobby');\n";
        }

        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE write_pipe = nullptr;
        REQUIRE(CreatePipe(&read_pipe, &write_pipe, &sa, 0));
        SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOA si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = write_pipe;
        si.hStdError = write_pipe;

        PROCESS_INFORMATION pi{};
        std::string cmd = "node \"" + script.string() + "\"";
        const BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                       CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        CloseHandle(write_pipe);
        REQUIRE(ok);
        process = pi.hProcess;
        CloseHandle(pi.hThread);

        char buffer[256]{};
        DWORD bytes = 0;
        std::string line;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            DWORD avail = 0;
            if (PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                if (ReadFile(read_pipe, buffer, sizeof(buffer) - 1, &bytes, nullptr) && bytes > 0) {
                    line.append(buffer, bytes);
                    const auto nl = line.find('\n');
                    if (nl != std::string::npos) {
                        url = line.substr(0, nl);
                        while (!url.empty() && (url.back() == '\r' || url.back() == ' ')) url.pop_back();
                        break;
                    }
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        REQUIRE_FALSE(url.empty());
    }

    ~LobbyFixtureProcess()
    {
        if (process) {
            TerminateProcess(process, 0);
            WaitForSingleObject(process, 2000);
            CloseHandle(process);
        }
        if (read_pipe) CloseHandle(read_pipe);
    }
};

} // namespace

TEST_CASE("Quick Host requires approved local duel scenes and issues distinct seat tokens")
{
    TempRoot root("quick-host-approval");
    const auto draft = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels/ascent.draft.json";
    std::filesystem::copy_file(draft, root.path / "data/duels/ascent.draft.json",
                               std::filesystem::copy_options::overwrite_existing);

    auto empty_map = std::make_shared<av::net::MovementMap>();
    av::net::RoomToken guest_token{};
    CHECK_THROWS_AS(
        (void)aimval::connect_quick_local_duel(root.path, "ascent", "vandal", nullptr, guest_token, empty_map, 7),
        std::runtime_error);

    std::filesystem::copy_file(draft, root.path / "data/duels/ascent.json",
                               std::filesystem::copy_options::overwrite_existing);
    auto conn = aimval::connect_quick_local_duel(
        root.path, "ascent", "vandal", nullptr, guest_token, empty_map, 7);
    CHECK(conn.local != nullptr);
    CHECK_FALSE(conn.bot);
    CHECK(conn.token.room == guest_token.room);
    CHECK(conn.token.nonce != guest_token.nonce);
}

TEST_CASE("Quick Host invite validation rejects malformed invites")
{
    CHECK(aimval::valid_quick_invite("AbCdEfGhIjKlMnOpQrStUvWx"));
    CHECK(aimval::valid_quick_invite("aimval://quick/AbCdEfGhIjKlMnOpQrStUvWx"));
    CHECK(aimval::parse_quick_invite("  aimval://quick/AbCdEfGhIjKlMnOpQrStUvWx  ") ==
          "AbCdEfGhIjKlMnOpQrStUvWx");
    CHECK_FALSE(aimval::valid_quick_invite("ABC123"));
    CHECK_FALSE(aimval::valid_quick_invite("aimval://join/ABC123"));
    CHECK_FALSE(aimval::valid_quick_invite("../etc/passwd1234567890"));
}

TEST_CASE("Quick Host connects two actual peers over WebRTC DataChannel, rejects reused invite, and detects disconnect")
{
    TempRoot root("quick-host-e2e");
    const auto draft = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels/ascent.draft.json";
    std::filesystem::copy_file(draft, root.path / "data/duels/ascent.json",
                               std::filesystem::copy_options::overwrite_existing);

    LobbyFixtureProcess lobby(root.path);
    const std::wstring lobby_w(lobby.url.begin(), lobby.url.end());

    aimval::QuickHostSession host;
    aimval::QuickHostSession guest;
    host.start_host(root.path, {{}, "ascent", "duels", {}, "vandal"}, "HostPeer", 1, lobby_w);

    const auto invite_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (host.invite().empty() && host.state() != aimval::QuickHostSession::State::failed &&
           std::chrono::steady_clock::now() < invite_deadline) {
        host.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    INFO("host error: ", host.error());
    REQUIRE(host.state() != aimval::QuickHostSession::State::failed);
    REQUIRE_FALSE(host.invite().empty());

    guest.start_join(root.path, host.invite_link(), "GuestPeer", 3, lobby_w);
    // Let guest's join request claim the one-time invite before testing replay rejection.
    const auto claim_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (guest.state() == aimval::QuickHostSession::State::joining &&
           std::chrono::steady_clock::now() < claim_deadline) {
        guest.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }

    // Reused one-time invite is rejected.
    aimval::QuickHostSession intruder;
    intruder.start_join(root.path, host.invite_link(), "Intruder", 4, lobby_w);
    const auto reject_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (intruder.state() != aimval::QuickHostSession::State::failed &&
           std::chrono::steady_clock::now() < reject_deadline) {
        intruder.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    REQUIRE(intruder.state() == aimval::QuickHostSession::State::failed);
    CHECK(intruder.error().find("already used") != std::string::npos);

    const auto connect_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
    while ((!host.ready_to_connect() || !guest.ready_to_connect()) &&
           std::chrono::steady_clock::now() < connect_deadline) {
        host.poll();
        guest.poll();
        INFO("host state=", static_cast<int>(host.state()), " status=", host.status_text(),
             " err=", host.error(), " guest state=", static_cast<int>(guest.state()),
             " status=", guest.status_text(), " err=", guest.error());
        REQUIRE(host.state() != aimval::QuickHostSession::State::failed);
        REQUIRE(guest.state() != aimval::QuickHostSession::State::failed);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    INFO("host status=", host.status_text(), " guest status=", guest.status_text());
    REQUIRE(host.ready_to_connect());
    REQUIRE(guest.ready_to_connect());

    auto host_conn = host.take_connection();
    auto guest_conn = guest.take_connection();
    REQUIRE(host_conn.quick_peer != nullptr);
    REQUIRE(guest_conn.quick_peer != nullptr);

    // Oversized packets are rejected.
    std::string oversized(aimval::QuickPeer::maxPacketBytes + 1, 'x');
    CHECK_FALSE(guest_conn.quick_peer->send_packet(oversized));

    auto guest_peer = guest_conn.quick_peer;
    aimval::OnlineSession host_session(std::move(host_conn), root.path);
    aimval::OnlineSession guest_session(std::move(guest_conn), root.path);

    av::InputSample input{};
    aimval::PlayerSettings player{};
    player.binds = av::read_json(
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/input/default-binds.json");
    aimval::Settings settings{};
    for (int i = 0; i < 64; ++i) {
        (void)host_session.step(input, player, settings, av::sim::tick_seconds * 2, std::nullopt, false);
        (void)guest_session.step(input, player, settings, av::sim::tick_seconds * 2, std::nullopt, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(host_session.client().status() == av::net::Client::Status::connected);
    CHECK(guest_session.client().status() == av::net::Client::Status::connected);
    CHECK(host_session.client().seat() != guest_session.client().seat());
    CHECK(host_session.client().snapshot_count() > 0);
    CHECK(guest_session.client().snapshot_count() > 0);
    CHECK(host_session.duel_state().has_value());
    CHECK(guest_session.duel_state().has_value());

    // Closing the guest peer surfaces disconnect on the host.
    guest_peer->close();
    const auto dc_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (host_session.status() != "Connection lost" &&
           std::chrono::steady_clock::now() < dc_deadline) {
        (void)host_session.step(input, player, settings, av::sim::tick_seconds, std::nullopt, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(host_session.status() == "Connection lost");
}
