#include "ipc.hpp"

#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/net/duels.hpp"
#include "av/net/map_assets.hpp"
#include "av/net/rooms.hpp"
#include "av/sim/collision.hpp"
#include "av/sim/hitscan.hpp"

#include <rtc/rtc.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <deque>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace aimval::quick_host;

constexpr av::net::UdpEndpoint local_endpoint{0, 1};
constexpr av::net::UdpEndpoint guest_endpoint{0, 2};
constexpr std::uint64_t local_time = 1;
constexpr std::uint8_t quick_msg_packet = 0x01;
constexpr std::uint8_t quick_msg_token = 0x02;

bool valid_room_loadout(std::string_view weapon)
{
    return weapon == "random-early" || weapon == "random-mid" || weapon == "random-end" ||
        (!weapon.empty() && weapon.size() <= 24 &&
         weapon.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") == weapon.npos);
}

bool is_relay_candidate(std::string_view candidate)
{
    return candidate.find(" typ relay") != std::string_view::npos;
}

std::string filter_sdp_candidates(std::string_view sdp, bool relay_only)
{
    if (!relay_only) return std::string(sdp);
    std::string out;
    out.reserve(sdp.size());
    std::size_t pos = 0;
    while (pos < sdp.size()) {
        const auto nl = sdp.find('\n', pos);
        const auto end = nl == std::string_view::npos ? sdp.size() : nl + 1;
        auto line = sdp.substr(pos, end - pos);
        pos = end;
        auto trimmed = line;
        if (!trimmed.empty() && trimmed.back() == '\n') trimmed.remove_suffix(1);
        if (!trimmed.empty() && trimmed.back() == '\r') trimmed.remove_suffix(1);
        if ((trimmed.starts_with("a=candidate:") || trimmed.starts_with("candidate:")) &&
            !is_relay_candidate(trimmed)) {
            continue;
        }
        out.append(line);
    }
    return out;
}

std::filesystem::path resolve_map_collision_path(const std::filesystem::path& root, std::string_view map)
{
    const auto name = std::filesystem::path("aim-maps") / (std::string(map) + ".collision.json");
    for (auto dir = root; !dir.empty(); dir = dir.parent_path()) {
        if (const auto file = av::FileLayers::from_content(dir).resolve(name)) return *file;
        if (dir == dir.root_path()) break;
    }
    throw std::runtime_error("Missing map collision: " + name.string());
}

struct ChildState {
    HANDLE in_pipe{INVALID_HANDLE_VALUE};
    HANDLE out_pipe{INVALID_HANDLE_VALUE};
    HANDLE wake_event{nullptr};

    bool is_host{};
    bool relay_only{};
    std::string map;
    std::string weapon;
    std::filesystem::path root;

    // Host-only simulation state.
    av::sim::MovementRules rules = av::net::network_movement_rules();
    std::shared_ptr<av::net::MovementMap> terrain;
    std::shared_ptr<std::vector<av::net::DuelSetup>> setups;
    std::shared_ptr<av::net::DuelRules> duel_rules;
    std::future<void> host_prep;
    std::unique_ptr<av::net::Rooms> rooms;

    std::mutex send_mutex;
    std::mutex dc_mutex;
    int pc{0};
    int dc{0};
    int ctrl_dc{0};
    std::atomic_bool duel_open{false};
    std::atomic_bool ctrl_open{false};
    std::atomic_bool ready_sent{false};
    std::atomic_bool token_received{false};
    std::atomic_bool stopping{false};

    std::mutex rate_mutex;
    std::chrono::steady_clock::time_point rate_window{};
    std::size_t rate_count{};

    std::mutex queue_mutex;
    std::deque<std::string> local_inbound;
    std::deque<std::string> guest_inbound;

    void signal_wake() const
    {
        if (wake_event) SetEvent(wake_event);
    }

    bool send_ipc(MsgType type, std::string_view payload = {})
    {
        std::lock_guard lock(send_mutex);
        return write_ipc_frame(out_pipe, type, payload);
    }

    void fail_and_stop(std::string_view reason)
    {
        if (!stopping.exchange(true)) {
            (void)send_ipc(MsgType::peerClosed, reason);
            signal_wake();
        }
    }

    bool send_duel_dc(std::string_view bytes)
    {
        if (bytes.empty() || bytes.size() > maxGamePacketBytes || !duel_open.load()) return false;
        int channel = 0;
        {
            std::lock_guard lock(dc_mutex);
            channel = dc;
        }
        if (channel <= 0 || !rtcIsOpen(channel)) return false;
        std::string msg;
        msg.reserve(1 + bytes.size());
        msg.push_back(static_cast<char>(quick_msg_packet));
        msg.append(bytes);
        return rtcSendMessage(channel, msg.data(), static_cast<int>(msg.size())) >= 0;
    }

    bool send_ctrl_token(const av::net::RoomToken& token)
    {
        if (!ctrl_open.load()) return false;
        int channel = 0;
        {
            std::lock_guard lock(dc_mutex);
            channel = ctrl_dc;
        }
        if (channel <= 0 || !rtcIsOpen(channel)) return false;
        av::net::Writer writer;
        av::net::write_token(writer, token);
        if (writer.data.size() != roomTokenBytes) return false;
        std::string msg;
        msg.reserve(1 + writer.data.size());
        msg.push_back(static_cast<char>(quick_msg_token));
        msg.append(writer.data);
        return rtcSendMessage(channel, msg.data(), static_cast<int>(msg.size())) >= 0;
    }

    void maybe_become_ready()
    {
        if (!duel_open.load() || !ctrl_open.load() || stopping.load()) return;
        if (ready_sent.exchange(true)) return;
        (void)send_ipc(MsgType::peerOpen);
        if (!is_host) return;

        try {
            if (host_prep.valid()) host_prep.get();
            using namespace av::net;
            const auto secret = random_secret();
            const auto* movement = &rules;
            const auto effective_weapon = weapon.empty() ? std::string("vandal") : weapon;
            auto terrain_copy = terrain;
            auto duel_rules_copy = duel_rules;
            auto setups_copy = setups;
            const auto factory = [terrain_copy, movement, duel_rules_copy, setups_copy,
                                  effective_weapon](std::string_view, std::string_view) {
                return make_duel_simulation(terrain_copy, *movement, duel_rules_copy, setups_copy,
                                            std::random_device{}(), effective_weapon);
            };
            rooms = std::make_unique<Rooms>(1, secret, factory, RewindMode::enabled);
            std::string reply;
            const SendPacket receive = [&](UdpEndpoint, std::string_view bytes) { reply = bytes; };
            const auto nonce = random_tag();
            rooms->admin(local_endpoint, hello(Kind::adminHello, nonce), 0, receive);
            Reader reader(reply);
            if (read_kind(reader) != Kind::adminChallenge) {
                throw std::runtime_error("Quick host room handshake failed");
            }
            const auto proof = read_challenge(reader);
            if (!proof) throw std::runtime_error("Quick host room handshake failed");
            const auto host_seat = random_tag();
            auto guest_seat = random_tag();
            while (guest_seat == host_seat) guest_seat = random_tag();
            rooms->admin(local_endpoint, create_room_request(
                *proof, secret, map, "duels", {}, {host_seat, guest_seat}), 0, receive);
            reader = Reader(reply);
            Tag reply_nonce{}, id{};
            if (read_kind(reader) != Kind::roomCreated || !reader.get(reply_nonce) ||
                reply_nonce != nonce || !reader.get(id) || id == Tag{}) {
                throw std::runtime_error("Could not start Quick Host room");
            }
            const auto guest_token = issue_token(secret, id, local_time + 60, guest_seat);
            const auto host_token = issue_token(secret, id, local_time + 60, host_seat);
            if (!send_ctrl_token(guest_token)) {
                throw std::runtime_error("Could not send room token to peer");
            }
            av::net::Writer writer;
            av::net::write_token(writer, host_token);
            if (writer.data.size() != roomTokenBytes) {
                throw std::runtime_error("Invalid host room token size");
            }
            if (!send_ipc(MsgType::hostReady, writer.data)) {
                throw std::runtime_error("Could not send host ready state");
            }
            signal_wake();
        } catch (const std::exception& failure) {
            fail_and_stop(failure.what());
        }
    }

    static void RTC_API on_local_description(int, const char* sdp, const char*, void* ptr)
    {
        auto* self = static_cast<ChildState*>(ptr);
        if (!self || !sdp || self->stopping.load()) return;
        try {
            const auto filtered = filter_sdp_candidates(sdp, self->relay_only);
            const auto fp = extract_sdp_fingerprint(filtered);
            const nlohmann::json body{{"sdp", filtered}, {"fingerprint", fp}};
            (void)self->send_ipc(MsgType::localSdp, body.dump());
        } catch (const std::exception& failure) {
            self->fail_and_stop(failure.what());
        }
    }

    static void RTC_API on_local_candidate(int, const char* cand, const char*, void* ptr)
    {
        auto* self = static_cast<ChildState*>(ptr);
        if (!self || !cand || self->stopping.load()) return;
        if (self->relay_only && !is_relay_candidate(cand)) return;
        (void)self->send_ipc(MsgType::localCandidate, cand);
    }

    static void RTC_API on_state_change(int, rtcState state, void* ptr)
    {
        auto* self = static_cast<ChildState*>(ptr);
        if (!self) return;
        if (state == RTC_FAILED || state == RTC_CLOSED) {
            self->fail_and_stop("Peer connection closed");
        }
    }

    static void RTC_API on_duel_open(int, void* ptr)
    {
        auto* self = static_cast<ChildState*>(ptr);
        if (!self) return;
        self->duel_open.store(true);
        self->maybe_become_ready();
    }

    static void RTC_API on_ctrl_open(int, void* ptr)
    {
        auto* self = static_cast<ChildState*>(ptr);
        if (!self) return;
        self->ctrl_open.store(true);
        self->maybe_become_ready();
    }

    static void RTC_API on_dc_closed(int, void* ptr)
    {
        auto* self = static_cast<ChildState*>(ptr);
        if (self) self->fail_and_stop("Peer data channel closed");
    }

    static void RTC_API on_dc_error(int, const char*, void* ptr)
    {
        auto* self = static_cast<ChildState*>(ptr);
        if (self) self->fail_and_stop("Peer data channel error");
    }

    static void RTC_API on_duel_message(int, const char* message, int size, void* ptr)
    {
        auto* self = static_cast<ChildState*>(ptr);
        if (!self || !message || size < 2 ||
            size > static_cast<int>(maxGamePacketBytes + 1) || self->stopping.load()) {
            return;
        }
        const auto type = static_cast<std::uint8_t>(message[0]);
        if (type != quick_msg_packet) return;

        {
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard lock(self->rate_mutex);
            if (self->rate_window == std::chrono::steady_clock::time_point{} ||
                now - self->rate_window >= std::chrono::seconds(1)) {
                self->rate_window = now;
                self->rate_count = 0;
            }
            if (++self->rate_count > maxPacketsPerSecond) return;
        }

        const std::string_view payload(message + 1, static_cast<std::size_t>(size - 1));
        if (self->is_host) {
            {
                std::lock_guard lock(self->queue_mutex);
                if (self->guest_inbound.size() >= maxQueueDepth) return;
                self->guest_inbound.emplace_back(payload);
            }
            self->signal_wake();
        } else {
            (void)self->send_ipc(MsgType::inboundPacket, payload);
        }
    }

    static void RTC_API on_ctrl_message(int, const char* message, int size, void* ptr)
    {
        auto* self = static_cast<ChildState*>(ptr);
        if (!self || !message || self->is_host || self->stopping.load()) return;
        if (size != static_cast<int>(1 + roomTokenBytes)) return;
        if (static_cast<std::uint8_t>(message[0]) != quick_msg_token) return;
        if (self->token_received.exchange(true)) return;
        const std::string_view token_bytes(message + 1, roomTokenBytes);
        av::net::Reader reader(token_bytes);
        if (!av::net::read_token(reader)) {
            self->fail_and_stop("Invalid room token from host");
            return;
        }
        (void)self->send_ipc(MsgType::guestToken, token_bytes);
    }

    void attach_duel_channel(int channel)
    {
        {
            std::lock_guard lock(dc_mutex);
            if (dc != 0) {
                rtcClose(channel);
                rtcDeleteDataChannel(channel);
                return;
            }
            dc = channel;
        }
        rtcSetUserPointer(channel, this);
        rtcSetOpenCallback(channel, on_duel_open);
        rtcSetClosedCallback(channel, on_dc_closed);
        rtcSetErrorCallback(channel, on_dc_error);
        rtcSetMessageCallback(channel, on_duel_message);
        if (rtcIsOpen(channel)) {
            duel_open.store(true);
            maybe_become_ready();
        }
    }

    void attach_ctrl_channel(int channel)
    {
        {
            std::lock_guard lock(dc_mutex);
            if (ctrl_dc != 0) {
                rtcClose(channel);
                rtcDeleteDataChannel(channel);
                return;
            }
            ctrl_dc = channel;
        }
        rtcSetUserPointer(channel, this);
        rtcSetOpenCallback(channel, on_ctrl_open);
        rtcSetClosedCallback(channel, on_dc_closed);
        rtcSetErrorCallback(channel, on_dc_error);
        rtcSetMessageCallback(channel, on_ctrl_message);
        if (rtcIsOpen(channel)) {
            ctrl_open.store(true);
            maybe_become_ready();
        }
    }

    static void RTC_API on_data_channel(int, int channel, void* ptr)
    {
        auto* self = static_cast<ChildState*>(ptr);
        if (!self || channel <= 0 || self->stopping.load()) return;
        char label[64]{};
        const int len = rtcGetDataChannelLabel(channel, label, static_cast<int>(sizeof(label)));
        const std::string_view name = len > 0 ? std::string_view(label) : std::string_view{};
        if (name == "aimval-ctrl") {
            self->attach_ctrl_channel(channel);
        } else if (name == "aimval-duel") {
            self->attach_duel_channel(channel);
        } else {
            rtcClose(channel);
            rtcDeleteDataChannel(channel);
        }
    }

    void cleanup_rtc()
    {
        int duel = 0;
        int ctrl = 0;
        int peer = 0;
        {
            std::lock_guard lock(dc_mutex);
            duel = std::exchange(dc, 0);
            ctrl = std::exchange(ctrl_dc, 0);
            peer = std::exchange(pc, 0);
        }
        for (int ch : {duel, ctrl}) {
            if (ch > 0) {
                rtcSetOpenCallback(ch, nullptr);
                rtcSetClosedCallback(ch, nullptr);
                rtcSetErrorCallback(ch, nullptr);
                rtcSetMessageCallback(ch, nullptr);
                rtcClose(ch);
                rtcDeleteDataChannel(ch);
            }
        }
        if (peer > 0) {
            rtcSetDataChannelCallback(peer, nullptr);
            rtcSetLocalDescriptionCallback(peer, nullptr);
            rtcSetLocalCandidateCallback(peer, nullptr);
            rtcSetStateChangeCallback(peer, nullptr);
            rtcClosePeerConnection(peer);
            rtcDeletePeerConnection(peer);
        }
    }
};

void send_hello_error(HANDLE out_pipe, std::string_view error)
{
    const nlohmann::json ack{
        {"version", AV_QUICK_HOST_VERSION},
        {"protocol", quickHostProtocolVersion},
        {"ok", false},
        {"error", error},
    };
    (void)write_ipc_frame(out_pipe, MsgType::helloAck, ack.dump());
}

} // namespace

int main(int argc, char** argv)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);

    ChildState state;
    if (argc == 3 && std::string_view(argv[1]) == "--ipc") {
        const std::string_view arg(argv[2]);
        const auto comma = arg.find(',');
        if (comma != std::string_view::npos) {
            std::uintptr_t in_val = 0;
            std::uintptr_t out_val = 0;
            const auto* p1 = arg.data();
            const auto* p2 = arg.data() + comma + 1;
            const auto r1 = std::from_chars(p1, arg.data() + comma, in_val);
            const auto r2 = std::from_chars(p2, arg.data() + arg.size(), out_val);
            if (r1.ec == std::errc{} && r1.ptr == arg.data() + comma &&
                r2.ec == std::errc{} && r2.ptr == arg.data() + arg.size()) {
                state.in_pipe = reinterpret_cast<HANDLE>(in_val);
                state.out_pipe = reinterpret_cast<HANDLE>(out_val);
            }
        }
    }
    if (state.in_pipe == INVALID_HANDLE_VALUE || state.out_pipe == INVALID_HANDLE_VALUE ||
        !state.in_pipe || !state.out_pipe) {
        return 1;
    }

    state.wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!state.wake_event) return 1;

    const auto hello_frame = read_ipc_frame(state.in_pipe);
    if (!hello_frame || hello_frame->type != MsgType::hello) {
        send_hello_error(state.out_pipe, "Missing Quick Host hello");
        CloseHandle(state.wake_event);
        return 1;
    }

    std::vector<std::string> ice_urls;
    try {
        const auto doc = nlohmann::json::parse(hello_frame->payload);
        if (doc.at("version").get<std::string>() != AV_QUICK_HOST_VERSION ||
            doc.at("protocol").get<std::uint32_t>() != quickHostProtocolVersion) {
            throw std::runtime_error("Quick Host version or protocol mismatch");
        }
        const auto role = doc.at("role").get<std::string>();
        if (role != "host" && role != "guest") {
            throw std::runtime_error("Invalid Quick Host role");
        }
        state.is_host = (role == "host");
        state.map = doc.at("map").get<std::string>();
        state.weapon = doc.at("weapon").get<std::string>();
        const auto root_utf8 = doc.at("root").get<std::string>();
        if (root_utf8.empty()) throw std::runtime_error("Missing Quick Host root");
        state.root = std::filesystem::path(std::u8string_view(
            reinterpret_cast<const char8_t*>(root_utf8.data()), root_utf8.size()));

        if (!av::net::map_assets(state.map) || !valid_room_loadout(state.weapon)) {
            throw std::runtime_error("Unsupported Quick Host map or weapon");
        }
        state.relay_only = doc.value("relayOnly", false);
        if (doc.contains("iceServers") && doc["iceServers"].is_array()) {
            for (const auto& entry : doc["iceServers"]) {
                if (entry.is_string()) {
                    auto url = entry.get<std::string>();
                    if (!state.relay_only || url.starts_with("turn:") || url.starts_with("turns:")) {
                        ice_urls.push_back(std::move(url));
                    }
                }
            }
        }
        if (state.relay_only && ice_urls.empty()) {
            throw std::runtime_error("Quick Host relay unavailable");
        }
        if (state.is_host) {
            const auto data = state.root / "data";
            auto stages = av::net::load_duel_setups(data / "duels", state.map, false);
            if (stages.empty()) {
                throw std::runtime_error("No approved local duel scenes for this map");
            }
            state.setups = std::make_shared<std::vector<av::net::DuelSetup>>(std::move(stages));
            state.host_prep = std::async(std::launch::async, [&state, data]() {
                const auto collision_path = resolve_map_collision_path(state.root, state.map);
                state.terrain = std::make_shared<av::net::MovementMap>(av::net::MovementMap{
                    av::sim::CollisionWorld::load_map(collision_path), {},
                    av::sim::ProjectileWorld::load_map(collision_path)});
                state.duel_rules = std::make_shared<av::net::DuelRules>(data / "rulesets");
                av::net::find_duel_peeks(*state.setups, *state.terrain, state.rules);
            });
        }
    } catch (const std::exception& failure) {
        send_hello_error(state.out_pipe, failure.what());
        CloseHandle(state.wake_event);
        return 1;
    }

    const nlohmann::json ok_ack{
        {"version", AV_QUICK_HOST_VERSION},
        {"protocol", quickHostProtocolVersion},
        {"ok", true},
    };
    if (!state.send_ipc(MsgType::helloAck, ok_ack.dump())) {
        if (state.host_prep.valid()) {
            try { state.host_prep.get(); } catch (const std::exception&) {}
        }
        CloseHandle(state.wake_event);
        return 1;
    }

    rtcInitLogger(RTC_LOG_NONE, nullptr);
    try {
        std::vector<const char*> ptrs;
        ptrs.reserve(ice_urls.size());
        for (const auto& u : ice_urls) ptrs.push_back(u.c_str());

        rtcConfiguration config{};
        config.iceServers = ptrs.empty() ? nullptr : ptrs.data();
        config.iceServersCount = static_cast<int>(ptrs.size());
        config.iceTransportPolicy = state.relay_only ? RTC_TRANSPORT_POLICY_RELAY : RTC_TRANSPORT_POLICY_ALL;
        config.maxMessageSize = static_cast<int>(maxGamePacketBytes + 16);

        const int pc = rtcCreatePeerConnection(&config);
        if (pc <= 0) throw std::runtime_error("Could not create WebRTC peer connection");
        state.pc = pc;
        rtcSetUserPointer(pc, &state);
        rtcSetLocalDescriptionCallback(pc, ChildState::on_local_description);
        rtcSetLocalCandidateCallback(pc, ChildState::on_local_candidate);
        rtcSetStateChangeCallback(pc, ChildState::on_state_change);

        if (state.is_host) {
            rtcDataChannelInit duel_init{};
            duel_init.reliability.unordered = true;
            duel_init.reliability.unreliable = true;
            duel_init.reliability.maxRetransmits = 0;
            const int duel_dc = rtcCreateDataChannelEx(pc, "aimval-duel", &duel_init);
            if (duel_dc <= 0) throw std::runtime_error("Could not create WebRTC data channel");
            state.attach_duel_channel(duel_dc);

            rtcDataChannelInit ctrl_init{};
            const int ctrl_dc = rtcCreateDataChannelEx(pc, "aimval-ctrl", &ctrl_init);
            if (ctrl_dc <= 0) throw std::runtime_error("Could not create WebRTC control channel");
            state.attach_ctrl_channel(ctrl_dc);

            if (rtcSetLocalDescription(pc, nullptr) < 0) {
                throw std::runtime_error("Could not generate WebRTC offer");
            }
        } else {
            rtcSetDataChannelCallback(pc, ChildState::on_data_channel);
        }
    } catch (const std::exception& failure) {
        state.fail_and_stop(failure.what());
        if (state.host_prep.valid()) {
            try { state.host_prep.get(); } catch (const std::exception&) {}
        }
        state.cleanup_rtc();
        rtcCleanup();
        CloseHandle(state.wake_event);
        return 1;
    }

    std::jthread reader([&](std::stop_token) {
        while (!state.stopping.load()) {
            const auto frame = read_ipc_frame(state.in_pipe);
            if (!frame || frame->type == MsgType::shutdown) {
                state.stopping.store(true);
                state.signal_wake();
                break;
            }
            switch (frame->type) {
            case MsgType::remoteSdp: {
                try {
                    const auto doc = nlohmann::json::parse(frame->payload);
                    const auto type = doc.at("type").get<std::string>();
                    const auto sdp = filter_sdp_candidates(doc.at("sdp").get<std::string>(), state.relay_only);
                    const auto expected_fp = normalize_fingerprint_text(
                        doc.at("expectedFingerprint").get<std::string>());
                    if (extract_sdp_fingerprint(sdp) != expected_fp) {
                        throw std::runtime_error("Peer DTLS fingerprint mismatch");
                    }
                    if (rtcSetRemoteDescription(state.pc, sdp.c_str(), type.c_str()) < 0) {
                        throw std::runtime_error("Could not apply peer WebRTC description");
                    }
                } catch (const std::exception& failure) {
                    state.fail_and_stop(failure.what());
                }
                break;
            }
            case MsgType::remoteCandidate: {
                if (state.pc > 0 && (!state.relay_only || is_relay_candidate(frame->payload))) {
                    (void)rtcAddRemoteCandidate(state.pc, frame->payload.c_str(), nullptr);
                }
                break;
            }
            case MsgType::outboundPacket: {
                if (frame->payload.empty() || frame->payload.size() > maxGamePacketBytes) break;
                if (state.is_host) {
                    {
                        std::lock_guard lock(state.queue_mutex);
                        if (state.local_inbound.size() < maxQueueDepth) {
                            state.local_inbound.push_back(frame->payload);
                        }
                    }
                    state.signal_wake();
                } else {
                    (void)state.send_duel_dc(frame->payload);
                }
                break;
            }
            default:
                state.fail_and_stop("Unexpected IPC message");
                break;
            }
        }
    });

    if (state.is_host) {
        av::net::Tick tick = 1;
        auto next_tick = std::chrono::steady_clock::now();
        constexpr auto tick_interval = std::chrono::microseconds(1000000 / av::net::tickRate);
        const av::net::SendPacket send_to_peer = [&](av::net::UdpEndpoint to, std::string_view reply) {
            if (to == local_endpoint) {
                (void)state.send_ipc(MsgType::inboundPacket, reply);
            } else if (to == guest_endpoint) {
                (void)state.send_duel_dc(reply);
            }
        };

        while (!state.stopping.load()) {
            WaitForSingleObject(state.wake_event, 4);
            if (state.stopping.load()) break;

            if (state.rooms) {
                std::deque<std::string> local_pkts;
                std::deque<std::string> guest_pkts;
                {
                    std::lock_guard lock(state.queue_mutex);
                    local_pkts.swap(state.local_inbound);
                    guest_pkts.swap(state.guest_inbound);
                }
                for (const auto& pkt : local_pkts) {
                    state.rooms->receive(local_endpoint, pkt, tick, local_time, send_to_peer);
                }
                for (const auto& pkt : guest_pkts) {
                    state.rooms->receive(guest_endpoint, pkt, tick, local_time, send_to_peer);
                }
                const auto now = std::chrono::steady_clock::now();
                int steps = 0;
                while (now >= next_tick && steps < 8) {
                    (void)state.rooms->step(tick, send_to_peer);
                    ++tick;
                    next_tick += tick_interval;
                    ++steps;
                }
                if (now > next_tick + tick_interval * 8) {
                    next_tick = now;
                }
            }
        }
    } else {
        while (!state.stopping.load()) {
            WaitForSingleObject(state.wake_event, 50);
        }
    }

    state.stopping.store(true);
    CancelIoEx(state.in_pipe, nullptr);
    if (state.host_prep.valid()) {
        try { state.host_prep.get(); } catch (const std::exception&) {}
    }
    state.cleanup_rtc();
    rtcCleanup();
    CloseHandle(state.wake_event);
    return 0;
}
