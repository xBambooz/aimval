#pragma once

#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <future>
#include <numeric>
#include <set>
#include <string>
#include <vector>

namespace aimval {
inline bool account_hex(std::string_view value, std::size_t length)
{
    return value.size() == length && value.find_first_not_of("0123456789abcdef") == value.npos;
}

inline std::string public_lobby(std::wstring_view url)
{
    constexpr std::wstring_view suffix = L"/aimval/lobby";
    if (url.ends_with(L'/')) url.remove_suffix(1);
    if (!url.starts_with(L"https://") || !url.ends_with(suffix) || url.size() <= 8 + suffix.size()) return {};
    const auto host = url.substr(8, url.size() - 8 - suffix.size());
    if (host.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:") != host.npos)
        return {};
    std::string base;
    for (const auto c : url) base.push_back(static_cast<char>(c));
    return base;
}

inline bool discord_url(std::string_view url, const std::string& base)
{
    constexpr std::string_view prefix = "https://discord.com/oauth2/authorize?client_id=";
    if (base.empty() || !url.starts_with(prefix)) return false;
    url.remove_prefix(prefix.size());
    const auto end = url.find('&');
    if (end == 0 || end > 22 || url.substr(0, end).find_first_not_of("0123456789") != url.npos) return false;
    std::string expected = "&redirect_uri=";
    for (const auto c : base + "/callback") {
        if (c == ':') expected += "%3A";
        else if (c == '/') expected += "%2F";
        else expected += c;
    }
    expected += "&response_type=code&scope=identify&state=";
    url.remove_prefix(end);
    return url.starts_with(expected) && account_hex(url.substr(expected.size(), 48), 48) &&
           url.substr(expected.size() + 48) == "&prompt=consent";
}

inline bool valid_outfit(const nlohmann::json& profile, const nlohmann::json& options)
{
    const auto allowed = [&](const char* key, const nlohmann::json& value) {
        return value.is_string() && options.contains(key) && options.at(key).is_array() &&
               std::find(options.at(key).begin(), options.at(key).end(), value) != options.at(key).end();
    };
    for (const std::string key : {"avatar", "banner", "title"}) {
        if (!profile.contains(key) || !allowed((key + "s").c_str(), profile.at(key))) return false;
    }
    if (!profile.contains("badges") || !profile.at("badges").is_array() || profile.at("badges").size() > 4)
        return false;
    std::set<std::string> badges;
    for (const auto& badge : profile.at("badges"))
        if (!allowed("badges", badge) || !badges.insert(badge.get<std::string>()).second) return false;
    return true;
}

inline bool duel_season(std::string_view value)
{
    return value.size() == 7 && value.substr(4, 2) == "-Q" &&
           value.substr(0, 4).find_first_not_of("0123456789") == value.npos &&
           value[6] >= '1' && value[6] <= '4';
}

inline std::string previous_season(std::string_view period, const nlohmann::json& seasons)
{
    std::string previous;
    if (!duel_season(period) || !seasons.is_array()) return previous;
    for (const auto& item : seasons) {
        if (!item.is_string()) continue;
        const auto& value = item.get_ref<const std::string&>();
        if (duel_season(value) && value < period && value > previous) previous = value;
    }
    return previous;
}

inline bool is_own_standing(const nlohmann::json& row, std::string_view discord_id)
{
    return !discord_id.empty() && row.value("discordId", "") == discord_id;
}

inline double standings_headshot_rate(const nlohmann::json& row)
{
    const auto hits = row.at("hits").get<std::uint64_t>();
    return hits ? row.at("headshots").get<double>() / static_cast<double>(hits) : -1.0;
}

inline std::vector<int> standings_order(const nlohmann::json& rows, const std::string& key, bool descending)
{
    std::vector<int> order(rows.is_array() ? std::min<std::size_t>(rows.size(), 100) : 0);
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int lhs, int rhs) {
        const auto before = [descending](const auto& left, const auto& right) {
            return descending ? right < left : left < right;
        };
        if (key == "place") return before(lhs, rhs);
        const auto& left = rows[lhs];
        const auto& right = rows[rhs];
        if (key == "headshots") {
            const auto l = standings_headshot_rate(left), r = standings_headshot_rate(right);
            return (l < 0) != (r < 0) ? l >= 0 : before(l, r);
        }
        return before(left.at(key), right.at(key));
    });
    return order;
}

struct DuelAccount {
    using Json = nlohmann::json;
    using Clock = std::chrono::steady_clock;
    enum class Page { servers, standings, owner, player };
    Page page = Page::servers;
    Json owner, options, draft, board, player;
    std::string period, current_period, previous, player_id, key, operation, message;
    std::wstring endpoint;
    Clock::time_point expires{}, next_poll{};
    bool canceled{};
    std::future<Json> request;
    bool signing_in() const { return !key.empty() || operation == "login" || operation == "poll"; }
};
}
