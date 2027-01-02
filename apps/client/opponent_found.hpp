#pragma once

#include <optional>
#include <utility>

namespace aimval {

// True once when an opponent arrives after a real wait. The short gap between Duels never counts.
struct OpponentFound {
    static constexpr double shortest_wait = 3;
    std::optional<double> since;

    bool update(bool waiting, bool paired, double seconds)
    {
        if (waiting && !since) since = seconds;
        if (waiting || !paired) return false;
        const auto started = std::exchange(since, std::nullopt);
        return started && seconds - *started >= shortest_wait;
    }
};

} // namespace aimval
