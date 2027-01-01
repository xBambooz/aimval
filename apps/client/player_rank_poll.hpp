#pragma once

#include "player_rank.hpp"
#include <nlohmann/json.hpp>

#include <charconv>
#include <map>

namespace aimval {

using PlayerRankPoll = std::map<std::uint64_t, std::uint8_t>;

[[nodiscard]] inline PlayerRankPoll read_player_ranks(const nlohmann::json& reply)
{
    PlayerRankPoll ranks;
    const auto field = reply.find("playerRanks");
    if (field == reply.end() || !field->is_object()) return ranks;
    for (auto entry = field->begin(); entry != field->end(); ++entry) {
        std::uint64_t session{};
        const std::string& key = entry.key();
        const auto* end = key.data() + key.size();
        const auto parsed = std::from_chars(key.data(), end, session);
        if (parsed.ec != std::errc{} || parsed.ptr != end || session == 0 || key.front() == '0' ||
            !entry->is_number_integer()) continue;
        const auto tier = entry->get<std::uint64_t>();
        if (tier < player_rank_icons.size() && player_rank_icon(static_cast<unsigned>(tier)))
            ranks.emplace(session, static_cast<std::uint8_t>(tier));
    }
    return ranks;
}

} // namespace aimval
