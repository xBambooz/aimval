#pragma once

#include "ingame_hud.hpp"

#include "av/sim/abilities.hpp"
#include "av/sim/drill_round.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace aimval {

[[nodiscard]] inline bool is_hush_agent(av::sim::AgentId id) noexcept
{
    return id != av::sim::AgentId::none && av::sim::agent_name(id) == "hush";
}

[[nodiscard]] inline bool is_hush_hud(const IngameHudData& data) noexcept
{
    return is_hush_agent(data.agent) || data.self_agent == "hush";
}

inline void populate_hush_abilities(std::array<AbilitySlotHud, 4>& slots,
                                    const av::sim::AbilityView& view)
{
    const bool on = view.enabled;
    slots[0] = {view.hushFlowCharges, 1, on && view.hushFlowCharges > 0, view.hushFlowActive,
                view.hushFlowRing >= 0.f, "C"};
    for (std::size_t i = 0; i < 2; ++i) {
        // A die in the air stays available: the next press redirects it.
        const bool out = view.hushDiceOut[i];
        slots[i + 1] = {view.hushDiceCharges[i], 1, on && (view.hushDiceCharges[i] > 0 || out),
                        view.hushEquipping == static_cast<int>(i) + 1, out, i == 0 ? "Q" : "E"};
    }
    slots[3] = {view.hushUltCharges, 1,
                on && (view.hushUltCharges > 0 || view.hushUltSeconds > 0.f || view.hushUltOut),
                view.hushUltOut || view.hushEquipping == 3, false, "X"};
}

template <typename Duel>
concept HasDuelBlind = requires(const Duel& d) {
    d.blindFrom;
    d.blindUntil;
};

template <typename Duel>
[[nodiscard]] inline av::sim::DrillBlind duel_blind_from_snapshot(
    std::uint32_t server_tick, const Duel& duel, double client_seconds,
    double tick_seconds = av::sim::tick_seconds) noexcept
{
    if constexpr (HasDuelBlind<Duel>) {
        if (duel.blindUntil > duel.blindFrom &&
            server_tick >= duel.blindFrom &&
            server_tick < duel.blindUntil) {
            const double width = static_cast<double>(duel.blindUntil - duel.blindFrom) * tick_seconds;
            const double age = static_cast<double>(server_tick - duel.blindFrom) * tick_seconds;
            av::sim::DrillBlind blind{};
            blind.from = client_seconds - age;
            blind.until = blind.from + width;
            blind.seconds = width;
            blind.agent = "hush";
            return blind;
        }
    } else {
        (void)server_tick;
        (void)duel;
        (void)client_seconds;
        (void)tick_seconds;
    }
    return {};
}

// One duel blind, fixed in client time and at the flash that caused it. Snapshots only carry the tick
// window, and recomputing it every frame would shake the rays and drop the fade at the end.
class DuelBlind {
public:
    template <typename Duel>
    const av::sim::DrillBlind& update(std::uint32_t server_tick, const Duel& duel, double client_seconds,
                                      const av::sim::HushWorld& own, const av::sim::HushWorld& other)
    {
        const auto next = duel_blind_from_snapshot(server_tick, duel, client_seconds);
        if (next.from < 0) {
            // The server also clears it on death or a new round. A few ticks left is only clock drift.
            if (held_.remaining(client_seconds) > .1) held_ = {};
            window_ = {};
        } else if (const std::array window{duel.blindFrom, duel.blindUntil}; window != window_) {
            window_ = window;
            held_ = next;
            const auto from = static_cast<std::int64_t>(duel.blindFrom);
            const auto& a = own.bursts[0];
            const auto& b = other.bursts[0];
            const bool mine = a.tick >= 0 && (b.tick < 0 || std::abs(a.tick - from) <= std::abs(b.tick - from));
            held_.source = (mine ? a : b).position;
        }
        return held_;
    }

private:
    av::sim::DrillBlind held_;
    std::array<std::uint32_t, 2> window_{};
};

} // namespace aimval
