#pragma once

#include "av/net/map_assets.hpp"
#include "av/net/transport.hpp"
#include "tick_scheduler.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace av::server {

inline constexpr std::string_view statusPrefix = "AIMVAL_STATUS v1";
inline constexpr auto statusPadding = [] {
    std::array<char, net::maxDatagram> bytes{};
    std::copy(statusPrefix.begin(), statusPrefix.end(), bytes.begin());
    return bytes;
}();
inline constexpr std::string_view statusQuery(statusPadding.data(), statusPadding.size());

struct Config {
    std::string name = "AimVal";
    int maxRooms = 16;
};

struct RejectedScene {
    std::string map;
    std::string id;
    std::string reason;
};

inline nlohmann::json status_json(const Config& config, std::string_view version,
                                  std::string_view commit, std::uint64_t tick,
                                  std::chrono::seconds uptime, std::size_t rooms = 0,
                                  std::span<const RejectedScene> rejectedScenes = {})
{
    nlohmann::json result{
        {"name", config.name},
        {"version", version},
        {"commit", commit},
        {"tick", tick},
        {"uptimeSeconds", uptime.count()},
        {"tickRate", tickRate},
        {"rooms", rooms},
        {"maxRooms", config.maxRooms},
        {"gameUdpVersion", net::gameUdpVersion},
        {"previousGameUdpVersion", net::previousGameUdpVersion},
        {"movementRuleset", net::networkMovementRuleset},
        {"adminProtocolVersion", net::adminProtocolVersion},
    };
    if (!rejectedScenes.empty()) {
        auto list = nlohmann::json::array();
        for (const auto& entry : rejectedScenes) {
            list.push_back({{"map", entry.map}, {"id", entry.id}, {"reason", entry.reason}});
            result["rejectedScenes"] = list;
            if (result.dump().size() > net::maxDatagram) {
                list.erase(list.end() - 1);
                result["rejectedScenes"] = list;
                break;
            }
        }
        if (list.empty()) {
            result.erase("rejectedScenes");
        }
    }
    return result;
}

[[nodiscard]] inline bool is_status_query(std::string_view packet)
{
    return packet == statusQuery;
}

class StatusCache {
public:
    template <class Build>
    const std::string& get(std::uint64_t tick, Build&& build)
    {
        if (!valid_ || tick_ != tick) {
            cached_ = build();
            tick_ = tick;
            valid_ = true;
        }
        return cached_;
    }

    void invalidate() { valid_ = false; }

private:
    std::uint64_t tick_ = 0;
    bool valid_ = false;
    std::string cached_;
};

template <class Status>
bool respond_to_status(const net::UdpSocket& socket, net::UdpEndpoint from,
                       std::string_view packet, Status make_status)
{
    if (!is_status_query(packet)) {
        return false;
    }
    const auto& reply = make_status();
    if (reply.size() <= packet.size()) {
        static_cast<void>(socket.send(from, reply));
    }
    return true;
}

template <class CanContinue, class Receive>
void receive_datagrams_budgeted(const net::UdpSocket& socket, int budget, CanContinue can_continue,
                                Receive receive)
{
    std::array<char, net::maxDatagram> buffer{};
    net::UdpEndpoint sender{};
    for (int i = 0; i < budget && can_continue(); ++i) {
        const auto packet = socket.receive(buffer, sender);
        if (!packet) {
            break;
        }
        if (!packet->empty()) {
            receive(sender, *packet);
        }
    }
}

template <class Receive>
void receive_datagrams(const net::UdpSocket& socket, int budget, Receive receive)
{
    receive_datagrams_budgeted(socket, budget, [] { return true; }, std::move(receive));
}

template <class Status>
void handle_status_requests(const net::UdpSocket& socket, Status make_status)
{
    receive_datagrams(socket, 8, [&](net::UdpEndpoint from, std::string_view packet) {
        respond_to_status(socket, from, packet, make_status);
    });
}

} // namespace av::server
