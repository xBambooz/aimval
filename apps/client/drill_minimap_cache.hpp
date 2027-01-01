#pragma once

#include "av/sim/drill_round.hpp"
#include "ingame_hud.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace aimval {

// Bot state and death-pulse age are fixed-tick data. Never use this for
// interpolated world/agent geometry or camera-dependent presentation.
class DrillMinimapCache {
public:
    constexpr void refresh(std::uint64_t tick, std::span<const av::sim::DrillBot> bots, bool has_map)
    {
        if (tick_ == tick && has_map_ == has_map) return;
        tick_ = tick;
        has_map_ = has_map;
        alive_ = 0;
        markers_.clear();
        pulses_.clear();
        spawners_.clear();
        for (const auto& bot : bots) {
            if (bot.alive) {
                ++alive_;
                if (bot.visible) {
                    markers_.push_back({static_cast<float>(bot.position.x + bot.offset.x),
                                        static_cast<float>(bot.position.z + bot.offset.z), true, 0});
                    spawners_.push_back(bot.spawnerId);
                }
                continue;
            }
            if (!has_map || !bot.visible || !bot.deathTick || *bot.deathTick < bot.bornTick) continue;
            constexpr double pulse_time = 5.0;
            const double age = (tick - *bot.deathTick) * av::sim::tick_seconds;
            if (age >= 0.0 && age < pulse_time) {
                pulses_.push_back({static_cast<float>(bot.position.x + bot.offset.x),
                                   static_cast<float>(bot.position.z + bot.offset.z),
                                   0.f, static_cast<float>(age), true, true});
            }
        }
    }

    [[nodiscard]] constexpr int alive() const { return alive_; }

    constexpr void write_markers(std::vector<MinimapMarker>& out) const { out = markers_; }
    template<class NumberOf>
    constexpr void write_ordered_markers(std::vector<MinimapMarker>& out, NumberOf&& number_of) const
    {
        write_markers(out);
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i].order = number_of(spawners_[i]);
    }
    constexpr void write_pulses(std::vector<MinimapPulse>& out) const { out = pulses_; }

private:
    // The session owns bots and recreates this cache on playback seeks. The
    // spawner views are valid until the next simulation tick (refresh first).
    std::optional<std::uint64_t> tick_;
    bool has_map_{};
    int alive_{};
    std::vector<MinimapMarker> markers_;
    std::vector<std::string_view> spawners_;
    std::vector<MinimapPulse> pulses_;
};

} // namespace aimval
