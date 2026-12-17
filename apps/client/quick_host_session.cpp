#include "online_session.hpp"
#include "lobby_http.hpp"
#include "quick_host_process.hpp"

#include "av/core/json.hpp"
#include "av/net/duels.hpp"
#include "av/net/lobby_protocol.hpp"
#include "av/net/map_assets.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace aimval {
namespace {

using quick_host::extract_sdp_fingerprint;
using quick_host::MsgType;
using quick_host::normalize_fingerprint_text;
using quick_host::quickHostProtocolVersion;

std::vector<std::string> parse_ice_urls(const nlohmann::json& list)
{
    std::vector<std::string> urls;
    if (!list.is_array()) return urls;
    for (const auto& entry : list) {
        if (!entry.is_object() || !entry.contains("urls")) continue;
        std::vector<std::string> raw;
        if (entry["urls"].is_string()) {
            raw.push_back(entry["urls"].get<std::string>());
        } else if (entry["urls"].is_array()) {
            for (const auto& u : entry["urls"]) {
                if (u.is_string()) raw.push_back(u.get<std::string>());
            }
        }
        const auto user = entry.value("username", std::string{});
        const auto pass = entry.value("credential", std::string{});
        for (const auto& u : raw) {
            if (!user.empty() && !pass.empty() &&
                (u.starts_with("turn:") || u.starts_with("turns:"))) {
                urls.push_back(turn_url(u, user, pass));
            } else {
                urls.push_back(u);
            }
        }
    }
    return urls;
}

nlohmann::json quick_lobby_request(const std::filesystem::path& root, const nlohmann::json& command,
                                   std::wstring_view lobby_override)
{
    Lobby lobby(root, lobby_override);
    const auto op = command.value("op", std::string{});
    if (op == "ice" || op == "host" || op == "join" || op == "guest") lobby.check_protocols();
    return lobby.post(L"/quick", command);
}

std::string path_to_utf8(const std::filesystem::path& path)
{
    const auto u8 = path.u8string();
    return {reinterpret_cast<const char*>(u8.data()), u8.size()};
}

bool is_relay_candidate(std::string_view cand)
{
    return cand.find(" typ relay") != std::string_view::npos;
}

std::vector<std::string> filter_relay_ice_urls(std::vector<std::string> urls, bool relay_only)
{
    if (!relay_only) return urls;
    std::erase_if(urls, [](const std::string& url) {
        return !url.starts_with("turn:") && !url.starts_with("turns:");
    });
    if (urls.empty()) {
        throw std::runtime_error("Quick Host relay unavailable");
    }
    return urls;
}

void filter_relay_candidates(std::vector<std::string>& candidates, bool relay_only)
{
    if (!relay_only) return;
    std::erase_if(candidates, [](const std::string& cand) {
        return !is_relay_candidate(cand);
    });
}

} // namespace

struct QuickPeer::Impl {
    QuickHostChildProcess child;
    std::mutex mutex;
    std::condition_variable cv;
    std::atomic_bool open{false};
    std::atomic_bool closed{false};
    std::atomic_size_t dropped{0};

    bool hello_done{false};
    bool hello_ok{false};
    std::string hello_error;
    std::string close_reason;

    std::deque<std::string> inbound;
    std::optional<av::net::RoomToken> guest_token;
    std::optional<av::net::RoomToken> host_token;

    std::string local_sdp;
    std::string local_fp;
    std::vector<std::string> pending_candidates;

    void handle_frame(quick_host::IpcFrame frame)
    {
        switch (frame.type) {
        case MsgType::helloAck: {
            bool ok = false;
            std::string err;
            try {
                const auto doc = nlohmann::json::parse(frame.payload);
                const auto ver = doc.at("version").get<std::string>();
                const auto proto = doc.at("protocol").get<std::uint32_t>();
                if (ver != AV_QUICK_HOST_VERSION || proto != quickHostProtocolVersion) {
                    err = "Quick Host helper version mismatch";
                } else {
                    ok = doc.value("ok", false);
                    if (!ok) err = doc.value("error", std::string("Quick Host helper rejected session"));
                }
            } catch (const std::exception&) {
                err = "Invalid Quick Host helper handshake";
            }
            {
                std::lock_guard lock(mutex);
                hello_ok = ok;
                hello_error = std::move(err);
                hello_done = true;
            }
            cv.notify_all();
            break;
        }
        case MsgType::localSdp: {
            try {
                const auto doc = nlohmann::json::parse(frame.payload);
                auto fp = normalize_fingerprint_text(doc.at("fingerprint").get<std::string>());
                auto sdp = doc.at("sdp").get<std::string>();
                std::lock_guard lock(mutex);
                local_fp = std::move(fp);
                local_sdp = std::move(sdp);
            } catch (const std::exception&) {
                dropped.fetch_add(1);
            }
            break;
        }
        case MsgType::localCandidate: {
            std::lock_guard lock(mutex);
            if (pending_candidates.size() < 32 && !frame.payload.empty()) {
                pending_candidates.push_back(std::move(frame.payload));
            }
            break;
        }
        case MsgType::peerOpen: {
            open.store(true);
            break;
        }
        case MsgType::peerClosed: {
            {
                std::lock_guard lock(mutex);
                if (close_reason.empty()) close_reason = std::move(frame.payload);
            }
            open.store(false);
            closed.store(true);
            break;
        }
        case MsgType::hostReady: {
            if (frame.payload.size() != quick_host::roomTokenBytes) {
                dropped.fetch_add(1);
                break;
            }
            av::net::Reader reader(frame.payload);
            if (auto token = av::net::read_token(reader)) {
                std::lock_guard lock(mutex);
                host_token = *token;
            } else {
                dropped.fetch_add(1);
            }
            break;
        }
        case MsgType::guestToken: {
            if (frame.payload.size() != quick_host::roomTokenBytes) {
                dropped.fetch_add(1);
                break;
            }
            av::net::Reader reader(frame.payload);
            if (auto token = av::net::read_token(reader)) {
                std::lock_guard lock(mutex);
                if (!guest_token) guest_token = *token;
            } else {
                dropped.fetch_add(1);
            }
            break;
        }
        case MsgType::inboundPacket: {
            if (frame.payload.empty() || frame.payload.size() > maxPacketBytes) {
                dropped.fetch_add(1);
                break;
            }
            std::lock_guard lock(mutex);
            if (inbound.size() >= maxQueueDepth) {
                dropped.fetch_add(1);
                break;
            }
            inbound.push_back(std::move(frame.payload));
            break;
        }
        default:
            dropped.fetch_add(1);
            break;
        }
    }

    void handle_close()
    {
        open.store(false);
        closed.store(true);
        {
            std::lock_guard lock(mutex);
            if (!hello_done) {
                hello_done = true;
                hello_ok = false;
                if (hello_error.empty()) {
                    const auto code = child.exit_code();
                    hello_error = "Quick Host helper exited during startup (code=" +
                        std::to_string(code) + ")";
                }
            }
        }
        cv.notify_all();
    }
};

QuickPeer::QuickPeer() : impl_(std::make_unique<Impl>()) {}

QuickPeer::~QuickPeer() { close(); }

bool QuickPeer::send_packet(std::string_view bytes)
{
    if (!impl_ || !impl_->open.load() || impl_->closed.load() ||
        bytes.empty() || bytes.size() > maxPacketBytes) {
        return false;
    }
    return impl_->child.send(MsgType::outboundPacket, bytes);
}

bool QuickPeer::send_token(const av::net::RoomToken&)
{
    return false;
}

void QuickPeer::drain_packets(std::vector<std::string>& out)
{
    if (!impl_) return;
    std::lock_guard lock(impl_->mutex);
    while (!impl_->inbound.empty()) {
        out.push_back(std::move(impl_->inbound.front()));
        impl_->inbound.pop_front();
    }
}

std::optional<av::net::RoomToken> QuickPeer::take_guest_token()
{
    if (!impl_) return std::nullopt;
    std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->guest_token, std::nullopt);
}

bool QuickPeer::is_open() const { return impl_ && impl_->open.load() && !impl_->closed.load(); }
bool QuickPeer::is_closed() const { return !impl_ || impl_->closed.load(); }
std::size_t QuickPeer::dropped_packets() const { return impl_ ? impl_->dropped.load() : 0; }
std::uint32_t QuickPeer::child_process_id() const { return impl_ ? impl_->child.process_id() : 0; }

void QuickPeer::close()
{
    if (!impl_) return;
    impl_->open.store(false);
    impl_->closed.store(true);
    impl_->child.close();
}

struct QuickHostSession::Impl {
    Role role{Role::host};
    State state{State::idle};
    bool relay_only{false};
    std::string guest_token;
    std::filesystem::path root;
    std::wstring lobby_override;
    std::string name;
    int color{};
    std::string map;
    std::string weapon{"vandal"};
    std::string invite;
    std::string ticket;
    std::string opponent_name;
    int opponent_color{1};
    std::string expected_remote_fp;
    std::string status_text;
    std::string error;

    std::shared_ptr<QuickPeer> peer;
    std::size_t remote_cursor{};
    bool remote_desc_set{};
    bool answer_sent{};
    bool local_offer_sent{};

    std::future<nlohmann::json> rpc;
    std::string rpc_op;
    std::chrono::steady_clock::time_point next_poll{};
    std::chrono::steady_clock::time_point deadline{};
    std::optional<RoomConnection> ready_connection;

    void close_invite()
    {
        if (!rpc.valid() && (invite.empty() || ticket.empty())) return;
        // A canceled create or join may still return a ticket. Release it off the UI thread.
        std::thread([pending = std::move(rpc), root = root, lobby = lobby_override,
                     code = invite, key = ticket]() mutable {
            if (pending.valid()) {
                try {
                    const auto response = pending.get();
                    if (code.empty()) code = response.value("invite", std::string{});
                    if (key.empty()) key = response.value("hostTicket",
                        response.value("guestTicket", std::string{}));
                } catch (const std::exception&) {}
            }
            if (code.empty() || key.empty()) return;
            try {
                (void)quick_lobby_request(root, {{"op", "close"}, {"invite", code}, {"ticket", key}}, lobby);
            } catch (const std::exception&) {}
        }).detach();
    }

    void launch_child(const std::vector<std::string>& ice_urls)
    {
        peer = std::make_shared<QuickPeer>();
        auto* raw_peer = peer->impl_.get();
        const auto child_exe = av::executable_folder() / L"aimval_quick_host.exe";
        raw_peer->child.launch(
            child_exe,
            root,
            [raw_peer](quick_host::IpcFrame frame) { raw_peer->handle_frame(std::move(frame)); },
            [raw_peer]() { raw_peer->handle_close(); });

        const nlohmann::json hello{
            {"version", AV_QUICK_HOST_VERSION},
            {"protocol", quickHostProtocolVersion},
            {"role", role == Role::host ? "host" : "guest"},
            {"root", path_to_utf8(root)},
            {"map", map},
            {"weapon", weapon},
            {"relayOnly", relay_only},
            {"iceServers", ice_urls},
        };
        if (!raw_peer->child.send(MsgType::hello, hello.dump())) {
            peer->close();
            throw std::runtime_error("Could not send Quick Host handshake");
        }

        std::unique_lock lock(raw_peer->mutex);
        if (!raw_peer->cv.wait_for(lock, std::chrono::seconds(10),
                                   [raw_peer] { return raw_peer->hello_done; })) {
            lock.unlock();
            peer->close();
            throw std::runtime_error("Quick Host helper startup timed out");
        }
        if (!raw_peer->hello_ok) {
            const auto err = raw_peer->hello_error.empty()
                ? std::string("Quick Host helper failed")
                : raw_peer->hello_error;
            lock.unlock();
            peer->close();
            throw std::runtime_error(err);
        }
    }
};

QuickHostSession::QuickHostSession() = default;

nlohmann::json quick_host_capabilities(const std::filesystem::path& root, std::wstring_view lobby_override)
{
    try {
        auto caps = quick_lobby_request(root, {{"op", "caps"}}, lobby_override);
        return caps.value("version", 0) == 1 ? caps : nlohmann::json(nullptr);
    } catch (const std::exception&) {
        return nullptr;
    }
}

QuickHostSession::~QuickHostSession() { cancel(); }

void QuickHostSession::start_host(const std::filesystem::path& root, RoomRequest request,
                                  std::string name, int color, std::wstring_view lobby_override,
                                  bool relay_only, bool as_guest)
{
    cancel();
    impl_ = std::make_unique<Impl>();
    auto& s = *impl_;
    s.role = Role::host;
    s.relay_only = relay_only;
    s.root = root;
    s.lobby_override = std::wstring(lobby_override);
    s.name = std::move(name);
    s.color = std::clamp(color, 0, 7);
    s.map = std::move(request.map);
    s.weapon = request.weapon.empty() ? std::string("vandal") : std::move(request.weapon);

    if (!av::net::map_assets(s.map) || !valid_room_loadout(s.weapon)) {
        s.state = State::failed;
        s.error = "Unsupported Quick Host map or weapon";
        return;
    }
    if (av::net::load_duel_setups(root / "data/duels", s.map, false).empty()) {
        s.state = State::failed;
        s.error = "No approved local duel scenes for this map";
        return;
    }

    s.state = State::hosting;
    s.status_text = "Preparing Quick Host...";
    s.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    s.rpc_op = as_guest ? "guest" : "ice";
    nlohmann::json ice_payload = as_guest ? nlohmann::json{{"op", "guest"}}
                                          : nlohmann::json{{"op", "ice"}, {"relayOnly", s.relay_only}};
    s.rpc = std::async(std::launch::async, quick_lobby_request, s.root,
                       std::move(ice_payload), s.lobby_override);
}

void QuickHostSession::start_join(const std::filesystem::path& root, std::string invite,
                                  std::string name, int color, std::wstring_view lobby_override,
                                  bool relay_only, bool as_guest)
{
    cancel();
    impl_ = std::make_unique<Impl>();
    auto& s = *impl_;
    s.role = Role::guest;
    s.relay_only = relay_only;
    s.root = root;
    s.lobby_override = std::wstring(lobby_override);
    s.name = std::move(name);
    s.color = std::clamp(color, 0, 7);

    try {
        s.invite = parse_quick_invite(invite);
    } catch (const std::exception& failure) {
        s.state = State::failed;
        s.error = failure.what();
        return;
    }

    s.state = State::joining;
    s.status_text = "Joining Quick Host...";
    s.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    s.rpc_op = as_guest ? "guest" : "join";
    nlohmann::json payload = as_guest ? nlohmann::json{{"op", "guest"}}
        : nlohmann::json{{"op", "join"}, {"invite", s.invite}, {"name", s.name}, {"color", s.color},
                         {"relayOnly", s.relay_only}};
    s.rpc = std::async(std::launch::async, quick_lobby_request, s.root, std::move(payload), s.lobby_override);
}

void QuickHostSession::poll()
{
    if (!impl_) return;
    auto& s = *impl_;
    if (s.state == State::idle || s.state == State::connected ||
        s.state == State::failed || s.state == State::closed) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (s.peer && s.peer->is_closed()) {
        s.state = State::failed;
        {
            std::lock_guard lock(s.peer->impl_->mutex);
            s.error = s.peer->impl_->close_reason.empty()
                ? std::string("Peer connection closed")
                : s.peer->impl_->close_reason;
        }
        return;
    }

    if (s.rpc.valid() && s.rpc.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const auto op = std::exchange(s.rpc_op, {});
        try {
            const auto response = s.rpc.get();
            if (response.value("closed", false)) {
                s.state = State::failed;
                s.error = "Quick Host session closed";
                if (s.peer) s.peer->close();
                return;
            }
            if (op == "guest") {
                // A guest session is one short-lived token for this room, never stored.
                s.guest_token = response.at("guestToken").get<std::string>();
                nlohmann::json next;
                if (s.role == Role::host) {
                    s.rpc_op = "ice";
                    next = {{"op", "ice"}, {"relayOnly", s.relay_only}, {"guestToken", s.guest_token}};
                } else {
                    s.rpc_op = "join";
                    next = {{"op", "join"}, {"invite", s.invite}, {"name", s.name}, {"color", s.color},
                            {"relayOnly", s.relay_only}, {"guestToken", s.guest_token}};
                }
                s.rpc = std::async(std::launch::async, quick_lobby_request, s.root, std::move(next),
                                   s.lobby_override);
                return;
            }
            if (op == "ice") {
                const auto ice_urls = filter_relay_ice_urls(
                    parse_ice_urls(response.value("iceServers", nlohmann::json::array())), s.relay_only);
                s.launch_child(ice_urls);
                s.status_text = "Creating Quick Host invite...";
            } else if (op == "host") {
                s.invite = response.at("invite").get<std::string>();
                s.ticket = response.at("hostTicket").get<std::string>();
                s.status_text = "Waiting for peer...";
                s.next_poll = now + std::chrono::milliseconds(400);
            } else if (op == "join") {
                s.ticket = response.at("guestTicket").get<std::string>();
                s.map = response.at("map").get<std::string>();
                s.weapon = response.at("weapon").get<std::string>();
                s.opponent_name = response.at("hostName").get<std::string>();
                s.opponent_color = std::clamp(response.value("hostColor", 0), 0, 7);
                s.expected_remote_fp = normalize_fingerprint_text(
                    response.at("hostFingerprint").get<std::string>());
                if (!av::net::map_assets(s.map) || !valid_room_loadout(s.weapon)) {
                    throw std::runtime_error("Unsupported Quick Host map or weapon");
                }
                const auto offer_sdp = response.at("offer").get<std::string>();
                if (extract_sdp_fingerprint(offer_sdp) != s.expected_remote_fp) {
                    throw std::runtime_error("Host DTLS fingerprint mismatch");
                }

                const auto ice_urls = filter_relay_ice_urls(
                    parse_ice_urls(response.value("iceServers", nlohmann::json::array())), s.relay_only);
                s.launch_child(ice_urls);
                const nlohmann::json remote_sdp{
                    {"type", "offer"},
                    {"sdp", offer_sdp},
                    {"expectedFingerprint", s.expected_remote_fp},
                };
                if (!s.peer->impl_->child.send(MsgType::remoteSdp, remote_sdp.dump())) {
                    throw std::runtime_error("Could not send host offer to Quick Host helper");
                }
                s.remote_desc_set = true;
                if (response.contains("candidates") && response["candidates"].is_array()) {
                    for (const auto& cand : response["candidates"]) {
                        if (cand.is_string()) {
                            const auto& cand_str = cand.get_ref<const std::string&>();
                            if (!s.relay_only || is_relay_candidate(cand_str)) {
                                (void)s.peer->impl_->child.send(MsgType::remoteCandidate, cand_str);
                            }
                        }
                    }
                    s.remote_cursor = response["candidates"].size();
                }
                s.state = State::connecting;
                s.status_text = "Connecting to host...";
                s.deadline = now + std::chrono::seconds(60);
                s.next_poll = now;
            } else if (op == "poll") {
                if (s.role == Role::host && response.value("claimed", false)) {
                    if (s.state == State::hosting) {
                        s.state = State::connecting;
                        s.deadline = now + std::chrono::seconds(60);
                        s.status_text = "Connecting to peer...";
                    }
                    s.opponent_name = response.value("guestName", std::string("Opponent"));
                    s.opponent_color = std::clamp(response.value("guestColor", 1), 0, 7);
                    if (!s.remote_desc_set && response.contains("answer") &&
                        response.contains("guestFingerprint")) {
                        s.expected_remote_fp = normalize_fingerprint_text(
                            response.at("guestFingerprint").get<std::string>());
                        const auto answer_sdp = response.at("answer").get<std::string>();
                        if (extract_sdp_fingerprint(answer_sdp) != s.expected_remote_fp) {
                            throw std::runtime_error("Peer DTLS fingerprint mismatch");
                        }
                        const nlohmann::json remote_sdp{
                            {"type", "answer"},
                            {"sdp", answer_sdp},
                            {"expectedFingerprint", s.expected_remote_fp},
                        };
                        if (!s.peer->impl_->child.send(MsgType::remoteSdp, remote_sdp.dump())) {
                            throw std::runtime_error("Could not send peer answer to Quick Host helper");
                        }
                        s.remote_desc_set = true;
                    }
                }
                if (s.remote_desc_set && response.contains("candidates") &&
                    response["candidates"].is_array()) {
                    for (const auto& cand : response["candidates"]) {
                        if (cand.is_string()) {
                            const auto& cand_str = cand.get_ref<const std::string&>();
                            if (!s.relay_only || is_relay_candidate(cand_str)) {
                                (void)s.peer->impl_->child.send(MsgType::remoteCandidate, cand_str);
                            }
                        }
                    }
                    s.remote_cursor = response.value("nextCursor", s.remote_cursor);
                }
                s.next_poll = now + std::chrono::milliseconds(400);
            } else if (op == "signal") {
                s.next_poll = now + std::chrono::milliseconds(200);
            }
        } catch (const std::exception& failure) {
            s.state = State::failed;
            s.error = failure.what();
            if (s.peer) s.peer->close();
            return;
        }
    }

    if (s.role == Role::host && !s.local_offer_sent && !s.rpc.valid() && s.peer) {
        std::string offer_sdp;
        std::string fp;
        std::vector<std::string> initial_candidates;
        {
            std::lock_guard lock(s.peer->impl_->mutex);
            offer_sdp = s.peer->impl_->local_sdp;
            fp = s.peer->impl_->local_fp;
            if (!offer_sdp.empty() && !fp.empty()) {
                initial_candidates.swap(s.peer->impl_->pending_candidates);
            }
        }
        if (!offer_sdp.empty() && !fp.empty()) {
            filter_relay_candidates(initial_candidates, s.relay_only);
            s.local_offer_sent = true;
            s.rpc_op = "host";
            nlohmann::json payload{
                {"op", "host"},
                {"name", s.name},
                {"color", s.color},
                {"map", s.map},
                {"weapon", s.weapon},
                {"fingerprint", fp},
                {"offer", offer_sdp},
                {"relayOnly", s.relay_only}
            };
            if (!s.guest_token.empty()) payload["guestToken"] = s.guest_token;
            if (!initial_candidates.empty()) payload["candidates"] = std::move(initial_candidates);
            s.rpc = std::async(std::launch::async, quick_lobby_request, s.root,
                               std::move(payload), s.lobby_override);
        }
        return;
    }

    if (s.peer && s.peer->is_open()) {
        if (s.role == Role::host) {
            std::optional<av::net::RoomToken> host_token;
            {
                std::lock_guard lock(s.peer->impl_->mutex);
                host_token = std::exchange(s.peer->impl_->host_token, std::nullopt);
            }
            if (host_token) {
                try {
                    auto terrain = load_online_terrain(s.root, s.map);
                    s.ready_connection = RoomConnection{
                        {}, s.map, "duels", s.weapon, *host_token, {}, std::move(terrain),
                        {}, {}, false, s.lobby_override, s.peer};
                    s.state = State::connected;
                    s.status_text = "Connected";
                    s.close_invite();
                } catch (const std::exception& failure) {
                    s.state = State::failed;
                    s.error = failure.what();
                    s.peer->close();
                }
            }
            return;
        }
        s.status_text = "Waiting for room token...";
        if (auto token = s.peer->take_guest_token()) {
            try {
                auto terrain = load_online_terrain(s.root, s.map);
                s.ready_connection = RoomConnection{
                    s.invite, s.map, "duels", s.weapon, *token, {}, std::move(terrain),
                    {}, {}, false, s.lobby_override, s.peer};
                s.state = State::connected;
                s.status_text = "Connected";
            } catch (const std::exception& failure) {
                s.state = State::failed;
                s.error = failure.what();
                s.peer->close();
            }
            return;
        }
    }

    if (now >= s.deadline) {
        s.state = State::failed;
        s.error = "Quick Host connection timed out";
        if (s.peer) s.peer->close();
        return;
    }

    if (!s.rpc.valid() && !s.ticket.empty()) {
        std::vector<std::string> candidates;
        std::string answer_sdp;
        std::string answer_fp;
        if (s.peer) {
            std::lock_guard lock(s.peer->impl_->mutex);
            candidates.swap(s.peer->impl_->pending_candidates);
            if (s.role == Role::guest && !s.answer_sent && !s.peer->impl_->local_sdp.empty() &&
                !s.peer->impl_->local_fp.empty()) {
                answer_sdp = s.peer->impl_->local_sdp;
                answer_fp = s.peer->impl_->local_fp;
                s.answer_sent = true;
            }
        }
        if (!answer_sdp.empty() || !candidates.empty()) {
            filter_relay_candidates(candidates, s.relay_only);
        }
        if (!answer_sdp.empty() || !candidates.empty()) {
            s.rpc_op = "signal";
            nlohmann::json payload{{"op", "signal"}, {"invite", s.invite}, {"ticket", s.ticket}};
            if (!answer_sdp.empty()) {
                payload["answer"] = std::move(answer_sdp);
                payload["fingerprint"] = std::move(answer_fp);
            }
            if (!candidates.empty()) payload["candidates"] = std::move(candidates);
            s.rpc = std::async(std::launch::async, quick_lobby_request, s.root,
                               std::move(payload), s.lobby_override);
        } else if (now >= s.next_poll) {
            s.rpc_op = "poll";
            nlohmann::json payload{
                {"op", "poll"},
                {"invite", s.invite},
                {"ticket", s.ticket},
                {"cursor", s.remote_cursor}
            };
            s.rpc = std::async(std::launch::async, quick_lobby_request, s.root,
                               std::move(payload), s.lobby_override);
        }
    }
}

void QuickHostSession::cancel()
{
    if (!impl_) return;
    auto& s = *impl_;
    if (s.state == State::closed) return;
    if (s.state != State::connected) {
        if (s.peer) s.peer->close();
        s.close_invite();
    }
    s.state = State::closed;
}

QuickHostSession::State QuickHostSession::state() const
{
    return impl_ ? impl_->state : State::idle;
}

QuickHostSession::Role QuickHostSession::role() const
{
    return impl_ ? impl_->role : Role::host;
}

bool QuickHostSession::relay_only() const
{
    return impl_ && impl_->relay_only;
}

const std::string& QuickHostSession::invite() const
{
    static const std::string empty;
    return impl_ ? impl_->invite : empty;
}

std::string QuickHostSession::invite_link() const
{
    return impl_ && !impl_->invite.empty() ? "aimval://quick/" + impl_->invite : std::string{};
}

const std::string& QuickHostSession::status_text() const
{
    static const std::string empty;
    return impl_ ? impl_->status_text : empty;
}

const std::string& QuickHostSession::error() const
{
    static const std::string empty;
    return impl_ ? impl_->error : empty;
}

const std::string& QuickHostSession::map() const
{
    static const std::string empty;
    return impl_ ? impl_->map : empty;
}

const std::string& QuickHostSession::weapon() const
{
    static const std::string empty;
    return impl_ ? impl_->weapon : empty;
}

const std::string& QuickHostSession::opponent_name() const
{
    static const std::string empty;
    return impl_ ? impl_->opponent_name : empty;
}

int QuickHostSession::opponent_color() const
{
    return impl_ ? impl_->opponent_color : 1;
}

bool QuickHostSession::ready_to_connect() const
{
    return impl_ && impl_->state == State::connected && impl_->ready_connection.has_value();
}

RoomConnection QuickHostSession::take_connection()
{
    if (!ready_to_connect()) throw std::runtime_error("Quick Host connection is not ready");
    auto connection = std::move(*impl_->ready_connection);
    impl_->ready_connection.reset();
    return connection;
}

} // namespace aimval
