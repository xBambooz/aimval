#pragma once
#include <algorithm>
#include <cmath>
#include <optional>

namespace aimval {

// A sequence schedules observed visual actions, not a full weapon simulation.
// Match the live input lifetimes: reload is active only until its authored
// weapon duration (or a later successful shot); inspect persists until an
// interrupt. A scripted reload/fire must not leave a stale inspect age.
class CaptureActionClock {
public:
    void reset() noexcept {
        inspect_.reset();
        reload_.reset();
    }

    void advance(double at) noexcept {
        if (reload_ && at >= reload_end_) reload_.reset();
    }

    void inspect(double at) noexcept {
        advance(at);
        if (!reload_ && std::isfinite(at)) inspect_ = at;
    }

    [[nodiscard]] bool reload(double at, double duration) noexcept {
        const auto end = at + duration;
        if (!std::isfinite(at) || !std::isfinite(duration) ||
            !(duration > 0.0) || !std::isfinite(end) || !(end > at)) return false;
        inspect_.reset();
        reload_ = at;
        reload_end_ = end;
        return true;
    }

    // A fire event represents a shot, not merely a trigger attempt.
    void fire() noexcept {
        inspect_.reset();
        reload_.reset();
    }

    [[nodiscard]] float inspect_age(double at) const noexcept {
        return inspect_ ? static_cast<float>(std::max(0.0, at - *inspect_)) : -1.f;
    }

    [[nodiscard]] float reload_age(double at) const noexcept {
        return reload_ && at < reload_end_
            ? static_cast<float>(std::max(0.0, at - *reload_)) : -1.f;
    }

private:
    std::optional<double> inspect_, reload_;
    double reload_end_{};
};

} // namespace aimval
