#include "../client/online_session.hpp"
#include "../client/quick_host_process.hpp"
#include <juice/juice.h>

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

TEST_CASE("Bot duels on this PC start in process with no lobby, ticket or socket")
{
    TempRoot root("this-pc-bot");
    const auto source = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels";
    std::filesystem::copy_file(source / "bot-ranks.json", root.path / "data/duels/bot-ranks.json",
                               std::filesystem::copy_options::overwrite_existing);
    aimval::RoomRequest request{{}, "ascent", "duels", "gold", "vandal"};
    request.local = true;
    auto empty_map = std::make_shared<av::net::MovementMap>();

    // No approved scenes means a clear failure that names the explicit alternative.
    try {
        (void)aimval::connect_room(root.path, request, L"http://127.0.0.1:1/unreachable");
        FAIL("expected missing scenes to fail");
    } catch (const std::exception& failure) {
        CHECK(std::string(failure.what()).find("Official (NAE)") != std::string::npos);
    }

    std::filesystem::copy_file(source / "ascent.draft.json", root.path / "data/duels/ascent.json",
                               std::filesystem::copy_options::overwrite_existing);
    auto conn = aimval::connect_local_duel(root.path, request, empty_map, 7);
    CHECK(conn.local != nullptr);
    CHECK(conn.bot);
    CHECK(conn.this_pc);
    CHECK(conn.bot_rank == "gold");
    CHECK(conn.code.empty());
    CHECK(conn.ticket.empty());
    CHECK(conn.quick_peer == nullptr);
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

    const auto connect_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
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
    CHECK(host_conn.local == nullptr);
    CHECK(host_conn.quick_peer->child_process_id() != 0);
    CHECK(guest_conn.quick_peer->child_process_id() != 0);
    CHECK(host_conn.quick_peer->child_process_id() != guest_conn.quick_peer->child_process_id());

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

TEST_CASE("Quick Host isolates child process with Low integrity, job teardown, and fail-closed checks")
{
    TempRoot root("quick-host-isolation");
    const auto child_exe = av::executable_folder() / L"aimval_quick_host.exe";
    REQUIRE(std::filesystem::is_regular_file(child_exe));

    // Fail closed on missing binary.
    CHECK_THROWS_AS(aimval::verify_quick_host_binary(root.path / "missing_quick_host.exe"),
                    std::runtime_error);

    const auto changed = root.path / "changed.exe";
    std::filesystem::copy_file(child_exe, changed);
    std::ofstream(changed, std::ios::binary | std::ios::app).put('x');
    CHECK_THROWS_AS(aimval::verify_quick_host_binary(changed), std::runtime_error);

    // Bounded IPC rejects oversized frames without sending.
    aimval::QuickHostChildProcess child;
    std::mutex mutex;
    std::condition_variable cv;
    std::optional<aimval::quick_host::IpcFrame> ack;
    bool closed = false;

    child.launch(
        child_exe,
        root.path,
        [&](aimval::quick_host::IpcFrame frame) {
            std::lock_guard lock(mutex);
            if (frame.type == aimval::quick_host::MsgType::helloAck) ack = std::move(frame);
            cv.notify_all();
        },
        [&]() {
            std::lock_guard lock(mutex);
            closed = true;
            cv.notify_all();
        });

    REQUIRE(child.is_alive());
    REQUIRE(child.process_id() != 0);

    // Verify Low integrity level and restricted token.
    HANDLE raw_token = nullptr;
    REQUIRE(OpenProcessToken(child.process_handle(), TOKEN_QUERY, &raw_token));
    DWORD il_size = 0;
    GetTokenInformation(raw_token, TokenIntegrityLevel, nullptr, 0, &il_size);
    REQUIRE(il_size > 0);
    std::vector<BYTE> il_buf(il_size);
    REQUIRE(GetTokenInformation(raw_token, TokenIntegrityLevel, il_buf.data(), il_size, &il_size));
    const auto* tml = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(il_buf.data());
    const DWORD rid = *GetSidSubAuthority(
        tml->Label.Sid, static_cast<DWORD>(*GetSidSubAuthorityCount(tml->Label.Sid) - 1));
    CHECK(rid == SECURITY_MANDATORY_LOW_RID);
    DWORD priv_size = 0;
    GetTokenInformation(raw_token, TokenPrivileges, nullptr, 0, &priv_size);
    REQUIRE(priv_size > 0);
    std::vector<BYTE> priv_buf(priv_size);
    REQUIRE(GetTokenInformation(raw_token, TokenPrivileges, priv_buf.data(), priv_size, &priv_size));
    const auto* privs = reinterpret_cast<const TOKEN_PRIVILEGES*>(priv_buf.data());
    CHECK(privs->PrivilegeCount <= 1);
    CloseHandle(raw_token);

    // Verify Job Object assignment and active-process / kill-on-close limits.
    BOOL in_job = FALSE;
    REQUIRE(IsProcessInJob(child.process_handle(), child.job_handle(), &in_job));
    CHECK(in_job == TRUE);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION job_info{};
    REQUIRE(QueryInformationJobObject(child.job_handle(), JobObjectExtendedLimitInformation,
                                      &job_info, sizeof(job_info), nullptr));
    CHECK((job_info.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) != 0);
    CHECK((job_info.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_ACTIVE_PROCESS) != 0);
    CHECK(job_info.BasicLimitInformation.ActiveProcessLimit == 1);

    // Oversized IPC frame is rejected locally.
    std::string oversized(aimval::quick_host::maxIpcFrameBytes, 'z');
    CHECK_FALSE(child.send(aimval::quick_host::MsgType::outboundPacket, oversized));

    // Version/protocol mismatch fails closed.
    const nlohmann::json bad_hello{
        {"version", "0.0.0-mismatch"},
        {"protocol", 999999},
        {"role", "guest"},
        {"root", root.path.string()},
        {"map", "ascent"},
        {"weapon", "vandal"},
        {"iceServers", nlohmann::json::array()},
    };
    REQUIRE(child.send(aimval::quick_host::MsgType::hello, bad_hello.dump()));
    {
        std::unique_lock lock(mutex);
        REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return ack.has_value() || closed; }));
        REQUIRE(ack.has_value());
        const auto doc = nlohmann::json::parse(ack->payload);
        CHECK_FALSE(doc.value("ok", true));
    }

    // Teardown terminates child process cleanly.
    HANDLE dup_proc = nullptr;
    REQUIRE(DuplicateHandle(GetCurrentProcess(), child.process_handle(), GetCurrentProcess(),
                            &dup_proc, SYNCHRONIZE, FALSE, 0));
    child.close();
    CHECK(WaitForSingleObject(dup_proc, 2000) == WAIT_OBJECT_0);
    CloseHandle(dup_proc);
}

TEST_CASE("Quick Host relay-only rejects anonymous signaling, missing TURN, and emits no local candidates")
{
    TempRoot root("quick-host-relay-only");
    const auto draft = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels/ascent.draft.json";
    std::filesystem::copy_file(draft, root.path / "data/duels/ascent.json",
                               std::filesystem::copy_options::overwrite_existing);

    LobbyFixtureProcess lobby(root.path);
    const std::wstring lobby_w(lobby.url.begin(), lobby.url.end());

    // Anonymous host with relayOnly=true is rejected by lobby (401).
    aimval::QuickHostSession anon_host;
    anon_host.start_host(root.path, {{}, "ascent", "duels", {}, "vandal"},
                         "HostPeer", 1, lobby_w, true);
    CHECK(anon_host.relay_only());
    const auto host_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (anon_host.state() != aimval::QuickHostSession::State::failed &&
           std::chrono::steady_clock::now() < host_deadline) {
        anon_host.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    REQUIRE(anon_host.state() == aimval::QuickHostSession::State::failed);
    CHECK_FALSE(anon_host.error().empty());

    // Create a direct invite, then verify anonymous join with relayOnly=true is rejected (401).
    aimval::QuickHostSession direct_host;
    direct_host.start_host(root.path, {{}, "ascent", "duels", {}, "vandal"},
                           "HostPeer", 1, lobby_w, false);
    const auto invite_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (direct_host.invite().empty() &&
           direct_host.state() != aimval::QuickHostSession::State::failed &&
           std::chrono::steady_clock::now() < invite_deadline) {
        direct_host.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    REQUIRE(direct_host.state() != aimval::QuickHostSession::State::failed);
    REQUIRE_FALSE(direct_host.invite().empty());

    aimval::QuickHostSession anon_guest;
    anon_guest.start_join(root.path, direct_host.invite_link(), "GuestPeer", 2, lobby_w, true);
    CHECK(anon_guest.relay_only());
    const auto guest_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (anon_guest.state() != aimval::QuickHostSession::State::failed &&
           std::chrono::steady_clock::now() < guest_deadline) {
        anon_guest.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    REQUIRE(anon_guest.state() == aimval::QuickHostSession::State::failed);
    CHECK_FALSE(anon_guest.error().empty());
    direct_host.cancel();

    // Child helper fails closed when relayOnly=true has no TURN server (empty or STUN-only).
    const auto child_exe = av::executable_folder() / L"aimval_quick_host.exe";
    for (const auto& ice_list : {nlohmann::json::array(),
                                 nlohmann::json::array({"stun:stun.l.google.com:19302"})}) {
        aimval::QuickHostChildProcess child;
        std::mutex mutex;
        std::condition_variable cv;
        std::optional<aimval::quick_host::IpcFrame> ack;
        bool closed = false;
        child.launch(
            child_exe,
            root.path,
            [&](aimval::quick_host::IpcFrame frame) {
                std::lock_guard lock(mutex);
                if (frame.type == aimval::quick_host::MsgType::helloAck) ack = std::move(frame);
                cv.notify_all();
            },
            [&]() {
                std::lock_guard lock(mutex);
                closed = true;
                cv.notify_all();
            });
        const nlohmann::json hello{
            {"version", AV_QUICK_HOST_VERSION},
            {"protocol", aimval::quick_host::quickHostProtocolVersion},
            {"role", "guest"},
            {"root", root.path.string()},
            {"map", "ascent"},
            {"weapon", "vandal"},
            {"relayOnly", true},
            {"iceServers", ice_list},
        };
        REQUIRE(child.send(aimval::quick_host::MsgType::hello, hello.dump()));
        std::unique_lock lock(mutex);
        REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return ack.has_value() || closed; }));
        REQUIRE(ack.has_value());
        const auto doc = nlohmann::json::parse(ack->payload);
        CHECK_FALSE(doc.value("ok", true));
        CHECK(doc.value("error", std::string{}).find("relay") != std::string::npos);
        lock.unlock();
        child.close();
    }

    // Require an authenticated relay allocation, not just an empty list of candidates.
    juice_server_credentials_t credentials{"1777777777:guest", "abc+123/xy=", 2};
    juice_server_config_t config{};
    config.bind_address = config.external_address = "127.0.0.1";
    config.credentials = &credentials;
    config.credentials_count = 1;
    config.max_allocations = 2;
    config.max_peers = 4;
    config.realm = "localhost";
    std::unique_ptr<juice_server_t, decltype(&juice_server_destroy)> server(
        juice_server_create(&config), juice_server_destroy);
    REQUIRE(server);
    const auto url = aimval::turn_url("turn:127.0.0.1:" + std::to_string(juice_server_get_port(server.get())),
                                     credentials.username, credentials.password);
    std::mutex relay_mutex;
    std::condition_variable relay_cv;
    std::optional<aimval::quick_host::IpcFrame> relay_ack;
    std::string local_sdp;
    std::vector<std::string> local_candidates;
    aimval::QuickHostChildProcess relay_child;
    relay_child.launch(
        child_exe,
        root.path,
        [&](aimval::quick_host::IpcFrame frame) {
            std::lock_guard lock(relay_mutex);
            if (frame.type == aimval::quick_host::MsgType::helloAck) {
                relay_ack = std::move(frame);
            } else if (frame.type == aimval::quick_host::MsgType::localSdp) {
                local_sdp = frame.payload;
            } else if (frame.type == aimval::quick_host::MsgType::localCandidate) {
                local_candidates.push_back(std::move(frame.payload));
            }
            relay_cv.notify_all();
        },
        []() {});
    const nlohmann::json relay_hello{
        {"version", AV_QUICK_HOST_VERSION},
        {"protocol", aimval::quick_host::quickHostProtocolVersion},
        {"role", "host"},
        {"root", root.path.string()},
        {"map", "ascent"},
        {"weapon", "vandal"},
        {"relayOnly", true},
        {"iceServers", nlohmann::json::array({url})},
    };
    REQUIRE(relay_child.send(aimval::quick_host::MsgType::hello, relay_hello.dump()));
    {
        std::unique_lock lock(relay_mutex);
        REQUIRE(relay_cv.wait_for(lock, std::chrono::seconds(5),
                                  [&] { return relay_ack.has_value() && !local_sdp.empty() && !local_candidates.empty(); }));
        const auto doc = nlohmann::json::parse(relay_ack->payload);
        REQUIRE(doc.value("ok", false));
    }
    {
        std::lock_guard lock(relay_mutex);
        const auto sdp_doc = nlohmann::json::parse(local_sdp);
        const auto sdp_text = sdp_doc.at("sdp").get<std::string>();
        CHECK(sdp_text.find(" typ host") == std::string::npos);
        CHECK(sdp_text.find(" typ srflx") == std::string::npos);
        for (const auto& cand : local_candidates) {
            CHECK(cand.find(" typ relay") != std::string::npos);
        }
    }
    relay_child.close();
}

// Real Cloudflare relay. Runs only when AIMVAL_TEST_TURN_CREDS_DIR points at a folder holding
// cf-turn-key-id and cf-turn-key-token (the same layout systemd LoadCredential provides).
TEST_CASE("Quick Host connects two guests through the real Cloudflare TURN relay")
{
    char creds[MAX_PATH]{};
    if (GetEnvironmentVariableA("AIMVAL_TEST_TURN_CREDS_DIR", creds, sizeof(creds)) == 0) {
        MESSAGE("AIMVAL_TEST_TURN_CREDS_DIR not set, skipping real relay test");
        return;
    }
    TempRoot root("quick-host-real-relay");
    const auto draft = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels/ascent.draft.json";
    std::filesystem::copy_file(draft, root.path / "data/duels/ascent.json",
                               std::filesystem::copy_options::overwrite_existing);

    // The lobby child inherits this, exactly like a systemd unit with LoadCredential.
    SetEnvironmentVariableA("CREDENTIALS_DIRECTORY", creds);
    LobbyFixtureProcess lobby(root.path);
    SetEnvironmentVariableA("CREDENTIALS_DIRECTORY", nullptr);
    const std::wstring lobby_w(lobby.url.begin(), lobby.url.end());

    aimval::QuickHostSession host;
    aimval::QuickHostSession guest;
    host.start_host(root.path, {{}, "ascent", "duels", {}, "vandal"}, "HostPeer", 1, lobby_w, true, true);
    const auto invite_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (host.invite().empty() && host.state() != aimval::QuickHostSession::State::failed &&
           std::chrono::steady_clock::now() < invite_deadline) {
        host.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    INFO("host error: ", host.error());
    REQUIRE_FALSE(host.invite().empty());
    CHECK(host.relay_only());

    guest.start_join(root.path, host.invite_link(), "GuestPeer", 3, lobby_w, true, true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while ((!host.ready_to_connect() || !guest.ready_to_connect()) &&
           std::chrono::steady_clock::now() < deadline) {
        host.poll();
        guest.poll();
        INFO("host=", host.status_text(), " ", host.error(), " guest=", guest.status_text(), " ", guest.error());
        REQUIRE(host.state() != aimval::QuickHostSession::State::failed);
        REQUIRE(guest.state() != aimval::QuickHostSession::State::failed);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    // Relay-only filters every host and srflx candidate, so a connected pair used the relay.
    REQUIRE(host.ready_to_connect());
    REQUIRE(guest.ready_to_connect());
}
