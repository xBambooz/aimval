#pragma once

#include "av/net/snapshots.hpp"
#include "av/net/transport.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <format>
#include <map>
#include <set>
#include <stop_token>
#include <thread>
#include <tuple>

namespace aimval::directory {
using nlohmann::json;

inline bool valid_code(std::string_view code)
{
    return code.size() == 6 && code.find_first_not_of("23456789ABCDEFGHJKLMNPQRSTUVWXYZ") == code.npos;
}

inline std::string code_from_invite(std::string_view value)
{
    constexpr std::string_view prefix = "aimval://join/";
    if (value.starts_with(prefix)) value.remove_prefix(prefix.size());
    auto code = std::string(value);
    for (auto& c : code) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return valid_code(code) ? code : std::string{};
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
            const bool quick = row.value("quickHost", false);
            const bool valid = quick ? code.size() == 24 &&
                code.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == code.npos
                : valid_code(code);
            if (!valid || map.empty() || map.size() > 48 || name.empty() || name.size() > 100 ||
                map.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != map.npos)
                continue;
            const bool arena = row.value("arena", false);
            const int count = number(row, "count");
            const auto mode = row.value("mode", "");
            const bool hosted = !quick && !arena &&
                (mode == "deathmatch" || mode == "duelpool" || mode == "practice");
            const int capacity = quick || arena || hosted ? number(row, "capacity") : 2;
            if (hosted && (capacity < 2 || capacity > (mode == "deathmatch" ? int(av::net::maxDeathmatchPlayers) : 64) ||
                           count < 0 || count > capacity)) continue;
            if (quick && (arena || capacity < 2 || capacity > 8 || count < 1 || count >= capacity))
                continue;
            json item{{"name", name}, {"map", map}, {"code", code}, {"arena", arena},
                      {"weapon", row.value("weapon", "")}, {"count", count},
                      {"capacity", capacity}, {"ping", -1}};
            const auto player_hosted = row.find("playerHosted");
            if (quick || (arena && code != "ARENA2") || row.value("modded", false) ||
                (player_hosted != row.end() && *player_hosted == true)) {
                item["playerHosted"] = true;
                const auto country = row.find("country");
                if (country != row.end() && country->is_string()) {
                    const auto& code = country->get_ref<const std::string&>();
                    if (code.size() == 2 && code != "XX" && code != "ZZ" &&
                        code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") == code.npos) item["country"] = code;
                }
            }
            if (hosted) {
                item["mode"] = mode;
                item["secondsLeft"] = number(row, "secondsLeft");
                item["version"] = row.value("gameUdpVersion", "");
            }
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
            }
            if (arena || hosted) {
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

// Unknown values stay last in either direction.
inline bool before(const json& left, const json& right, const std::string& key, bool descending)
{
    const auto l = left.value(key, json(-1)), r = right.value(key, json(-1));
    if ((l == -1) != (r == -1)) return r == -1;
    return descending ? l > r : l < r;
}

inline std::string unavailable(const json& row)
{
    if (row.value("offline", false)) return "Offline";
    const auto version = row.value("version", "");
    if (!version.empty() && version != av::net::gameUdpVersion) return "Version mismatch";
    if (number(row, "capacity") >= 0 && number(row, "count") >= number(row, "capacity")) return "Full";
    return {};
}

inline std::string ping_text(const json& row, std::string_view unknown = {})
{
    const int ping = number(row, "ping");
    return ping < 0 ? std::string(unknown) : std::format("{} ms", ping);
}

inline bool status(std::string_view bytes, std::string_view protocol = av::net::gameUdpVersion)
{
    const auto reply = json::parse(bytes, nullptr, false);
    const auto matches_protocol = [&](const char* field) {
        const auto it = reply.find(field);
        return it != reply.end() && it->is_string() &&
            it->get_ref<const std::string&>() == protocol;
    };
    return reply.is_object() &&
        (matches_protocol("gameUdpVersion") || matches_protocol("previousGameUdpVersion")) &&
        number(reply, "tickRate") == av::net::tickRate &&
        number(reply, "rooms") >= 0 && number(reply, "maxRooms") >= number(reply, "rooms") &&
        reply.contains("name") && reply["name"].is_string() && reply.contains("tick") &&
        reply["tick"].is_number_unsigned();
}

// The probe worker owns a copy of the cache until it finishes.
struct Probes {
    using Clock = std::chrono::steady_clock;
    using Key = std::tuple<std::string, int, std::string>;
    struct Sample { Clock::time_point until; int ms; };
    std::map<Key, Sample> cache;

    static Key key(const json& row)
    {
        return {row.value("address", ""), number(row, "port"), row.value("version", "")};
    }

    void apply(json& list) const
    {
        const auto now = Clock::now();
        for (auto& row : list) {
            const auto it = cache.find(key(row));
            row["ping"] = it != cache.end() && it->second.until > now && !row.value("offline", false)
                ? it->second.ms : -1;
        }
    }

    using Resolve = std::optional<av::net::UdpEndpoint> (*)(const std::string&, std::uint16_t,
        std::stop_token, Clock::time_point);

    void measure(json& list, std::stop_token stop = {}, Resolve resolve = nullptr)
    {
        using namespace std::chrono;
        using namespace av::net;
        if (stop.stop_requested()) return;
        const auto now = Clock::now();
        std::erase_if(cache, [&](const auto& entry) { return entry.second.until <= now; });
        struct Pending { UdpEndpoint peer; Key key; Clock::time_point sent; };
        std::vector<Pending> pending;
        UdpSocket socket;
        std::array<char, maxDatagram> query{};
        constexpr std::string_view prefix = "AIMVAL_STATUS v1";
        std::ranges::copy(prefix, query.begin());
        const auto deadline = now + milliseconds(450);
        const auto dns_deadline = now + milliseconds(150);
        std::map<std::string, std::optional<std::uint32_t>> addresses;
        const auto official = std::ranges::find_if(list, [](const auto& row) {
            return row.at("code") == "ARENA2";
        });
        const auto official_host = official == list.end() ? "" : official->value("address", "");
        int attempts = 0;
        for (const auto& row : list) {
            if (attempts == 16 || stop.stop_requested() || Clock::now() >= deadline) break;
            if (row.value("offline", false)) continue;
            const auto endpoint = key(row);
            const auto& [host, port, protocol] = endpoint;
            const bool official_endpoint = !row.value("playerHosted", false) &&
                (host == official_host || row.at("code") == "DMATCH");
            if (host.empty() || host.size() > 253 || port < 1 || port > 65535 || cache.contains(endpoint) ||
                protocol.empty() ||
                host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != host.npos ||
                (!official_endpoint && host.find_first_not_of("0123456789.") != host.npos)) continue;
            ++attempts;
            cache[endpoint] = {now + seconds(std::max<std::size_t>(15, ((list.size() + 15) / 16) * 5)), -1};
            try {
                const auto game_port = static_cast<std::uint16_t>(port);
                auto [it, inserted] = addresses.try_emplace(host);
                if (inserted) {
                    const auto peer = resolve ? resolve(host, game_port, stop, dns_deadline)
                        : std::optional{UdpSocket::resolve(host.c_str(), game_port)};
                    if (peer) it->second = peer->ipv4;
                }
                if (!it->second || stop.stop_requested() || Clock::now() >= deadline) continue;
                const UdpEndpoint peer{*it->second, game_port};
                const auto sent = Clock::now();
                if (socket.send(peer, {query.data(), query.size()})) pending.push_back({peer, endpoint, sent});
            } catch (const std::exception&) {}
        }
        std::array<char, maxDatagram> buffer{};
        while (!pending.empty() && !stop.stop_requested() && Clock::now() < deadline) {
            UdpEndpoint from{};
            const auto packet = socket.receive(buffer, from);
            if (!packet) {
                std::this_thread::sleep_for(milliseconds(1));
                continue;
            }
            const auto received = Clock::now();
            std::erase_if(pending, [&](const Pending& probe) {
                if (probe.peer != from || !status(*packet, std::get<2>(probe.key))) return false;
                const auto elapsed = ceil<milliseconds>(received - probe.sent).count();
                if (elapsed > 0 && elapsed <= 450) cache.at(probe.key).ms = static_cast<int>(elapsed);
                return true;
            });
        }
        if (!stop.stop_requested()) apply(list);
    }
};
}
