#pragma once

#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

namespace aimval {

// One pip of the kill wheel: offset from the wheel centre in pixels (y down) and the sprite
// rotation in radians (clockwise positive) that keeps the arc tangent to the ring.
struct KillPipSlot {
    float x{}, y{}, rotation{};
};

// openVaim Hwnlm6zD.js Ln(): n pips are spaced evenly around the ring, the newest one at the
// top, and two pips sit left and right. x = -r sin(a), y = -r cos(a), rotation = -a.
inline std::vector<KillPipSlot> kill_pip_slots(unsigned count, float radius)
{
    std::vector<KillPipSlot> slots;
    const auto n = count < 1 ? 1u : count;
    const auto step = 2.f * std::numbers::pi_v<float> / static_cast<float>(n);
    for (unsigned i = 0; i < n; ++i) {
        const auto angle = step * static_cast<float>(i + 1) +
                           (n == 2 ? std::numbers::pi_v<float> * .5f : 0.f);
        slots.push_back({-radius * std::sin(angle), -radius * std::cos(angle), -angle});
    }
    return slots;
}

// The session reports the round's whole kill list every frame. Returns the index of the first
// kill the banner has not shown yet and records the new total; a shorter list means a new round.
inline std::size_t first_unseen_kill(std::size_t& seen, std::size_t total)
{
    if (total < seen) {
        seen = 0;
    }
    const auto first = seen;
    seen = total;
    return first;
}

inline bool kill_banner_restart(double previous_seconds, double seconds,
                                std::size_t seen, std::size_t total)
{
    return seconds < previous_seconds || total < seen;
}

} // namespace aimval
