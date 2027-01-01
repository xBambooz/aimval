#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

namespace aimval {

struct SpectatorHud {
    std::string agent_id;
    std::string player_name;
    int color{-1};
    bool can_switch{};
};

struct SpectatorIdentity {
    std::string_view agent;
    int color{-1};
};

// The authoritative kit wins over conflicting/stale model metadata. Only a
// matching model color is usable; an absent identity stays absent.
constexpr SpectatorIdentity spectator_identity(std::string_view kit, std::string_view model, int color)
{
    if (kit.empty()) return {model, model.empty() ? -1 : color};
    return {kit, model == kit ? color : -1};
}

struct SpectatorCardLayout {
    float left, top, portrait, label_x;
};

constexpr float spectator_card_height(float scale) { return 64.f * scale; }
constexpr float spectator_chat_gap(float scale) { return 12.f * scale; }

// Match the chat's left gutter and move above actual rendered history, not a
// count of messages: a single long message can wrap to several rows.
constexpr SpectatorCardLayout spectator_card_layout(float height, float scale, float chat_top)
{
    const float portrait = spectator_card_height(scale);
    const float left = 24.f * scale;
    const float top = std::max(8.f * scale, std::min(.82f * height,
        chat_top - portrait - spectator_chat_gap(scale)));
    return {left, top, portrait, left + portrait + spectator_chat_gap(scale)};
}

constexpr int spectator_switch_direction(bool left_click, bool right_click, int wheel)
{
    if (left_click != right_click) return left_click ? -1 : 1;
    return wheel;
}

// The same candidate constraints as the arena scoreboard's Watch command.
// A wheel report is one switch, regardless of the number of its notches.
template<class Roster>
constexpr std::uint64_t spectator_switch_target(const Roster& roster,
    std::uint64_t self, std::uint64_t watched, int wheel)
{
    if (!self || !watched || !wheel) return 0;
    std::uint64_t first{}, last{}, before{}, after{};
    bool saw_watched = false;
    for (const auto& row : roster) {
        if (row.session == watched) {
            saw_watched = true;
            continue;
        }
        if (!row.session || row.session == self || !row.opponent || row.opponent == self) continue;
        if (!first) first = row.session;
        last = row.session;
        if (!saw_watched) before = row.session;
        else if (!after) after = row.session;
    }
    if (!saw_watched) return 0;
    if (wheel > 0) return before ? before : last;
    return after ? after : first;
}

} // namespace aimval
