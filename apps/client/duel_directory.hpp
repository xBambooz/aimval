#pragma once

#include "av/net/transport.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <map>
#include <set>
#include <thread>

namespace aimval::directory {
using nlohmann::json;

inline bool valid_code(std::string_view code)
{
    return code.size() == 6 && code.find_first_not_of("23456789ABCDEFGHJKLMNPQRSTUVWXYZ") == code.npos;
}

inline int number(const json& row, const char* key, int fallback = -1)
{
    const auto it = row.find(key);
    return it != row.end() && it->is_number_integer() && *it >= 0 && *it <= 99999999
        ? it->get<int>() : fallback;
}

inline json rooms(const json& input)
{
    json result = json::array();
    std::set<std::string> seen;
    for (const auto& row : input) {
        if (result.size() == 256) break;
        try {
            const auto code = row.at("code").get<std::string>();
            const auto map = row.at("map").get<std::string>();
            const auto name = row.at("name").get<std::string>();
            if (!valid_code(code) || map.empty() || map.size() > 48 || name.empty() || name.size() > 100 ||
                map.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != map.npos)
                continue;
            const bool arena = row.value("arena", false);
            json item{{"name", name}, {"map", map}, {"code", code}, {"arena", arena},
                      {"weapon", row.value("weapon", "")}, {"count", number(row, "count")},
                      {"capacity", arena ? number(row, "capacity") : 2}, {"ping", -1}};
            if (arena) {
                item["secondsLeft"] = number(row, "secondsLeft");
                item["version"] = row.value("gameUdpVersion", "");
                item["offline"] = row.value("offline", false);
                if (row.contains("abilities") && row["abilities"].is_boolean()) item["abilities"] = row["abilities"];
                item["forceDefaultModel"] = row.value("forceDefaultModel", false);
                if (row.contains("allowedAgents") && row["allowedAgents"].is_array()) {
                    for (const auto& agent : row["allowedAgents"])
                        if (agent.is_string() && agent.get_ref<const std::string&>().size() <= 32 &&
                            item["allowedAgents"].size() < 64) item["allowedAgents"].push_back(agent);
                }
                item["address"] = row.value("address", "");
                item["port"] = number(row, "port");
            }
            if (seen.insert(code).second) result.push_back(std::move(item));
        } catch (const json::exception&) {
            // A malformed listing must not hide the other servers.
        }
    }
    return result;
}

inline std::string unavailable(const json& row)
{
    if (row.value("offline", false)) return "Offline";
    const auto version = row.value("version", "");
    if (!version.empty() && version != av::net::gameUdpVersion) return "Version mismatch";
    if (number(row, "capacity") >= 0 && number(row, "count") >= number(row, "capacity")) return "Full";
    return {};
}

inline bool status(std::string_view bytes)
{
    const auto reply = json::parse(bytes, nullptr, false);
    return reply.is_object() && reply.contains("gameUdpVersion") &&
        reply["gameUdpVersion"] == std::string(av::net::gameUdpVersion) &&
        number(reply, "tickRate") == av::net::tickRate &&
        number(reply, "rooms") >= 0 && number(reply, "maxRooms") >= number(reply, "rooms") &&
        reply.contains("name") && reply["name"].is_string() && reply.contains("tick") &&
        reply["tick"].is_number_unsigned();
}

// Owned by the single list worker. Only directory arenas can supply endpoints.
struct Probes {
    using Clock = std::chrono::steady_clock;
    using Key = std::pair<std::string, int>;
    struct Sample { Clock::time_point until; int ms; };
    std::map<Key, Sample> cache;

    void measure(json& list)
    {
        using namespace std::chrono;
        using namespace av::net;
        const auto now = Clock::now();
        std::erase_if(cache, [&](const auto& entry) { return entry.second.until <= now; });
        struct Pending { UdpEndpoint peer; Key key; Clock::time_point sent; };
        std::vector<Pending> pending;
        UdpSocket socket;
        std::array<char, maxDatagram> query{};
        constexpr std::string_view prefix = "AIMVAL_STATUS v1";
        std::ranges::copy(prefix, query.begin());
        const auto key = [](const json& row) { return Key{row.value("address", ""), number(row, "port")}; };
        for (const auto& row : list) {
            if (pending.size() == 16) break;
            if (!row.value("arena", false) || row.value("version", "") != gameUdpVersion ||
                row.value("offline", false)) continue;
            const auto endpoint = key(row);
            const auto& [host, port] = endpoint;
            if (host.empty() || host.size() > 253 || port < 1 || port > 65535 || cache.contains(endpoint) ||
                host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != host.npos ||
                (row.at("code") != "ARENA2" && host.find_first_not_of("0123456789.") != host.npos)) continue;
            cache[endpoint] = {now + seconds(std::max<std::size_t>(15, ((list.size() + 15) / 16) * 5)), -1};
            try {
                const auto peer = UdpSocket::resolve(host.c_str(), static_cast<std::uint16_t>(port));
                const auto sent = Clock::now();
                if (socket.send(peer, {query.data(), query.size()})) pending.push_back({peer, endpoint, sent});
            } catch (const std::exception&) {}
        }
        std::array<char, maxDatagram> buffer{};
        const auto deadline = Clock::now() + milliseconds(450);
        while (!pending.empty() && Clock::now() < deadline) {
            UdpEndpoint from{};
            const auto packet = socket.receive(buffer, from);
            if (!packet) {
                std::this_thread::sleep_for(milliseconds(1));
                continue;
            }
            const auto found = std::ranges::find(pending, from, &Pending::peer);
            if (found == pending.end() || !status(*packet)) continue;
            const auto elapsed = ceil<milliseconds>(Clock::now() - found->sent).count();
            if (elapsed > 0 && elapsed <= 450) cache.at(found->key).ms = static_cast<int>(elapsed);
            pending.erase(found);
        }
        for (auto& row : list) {
            if (const auto it = cache.find(key(row)); it != cache.end() && row.value("version", "") == gameUdpVersion)
                row["ping"] = it->second.ms;
        }
    }
};
}
