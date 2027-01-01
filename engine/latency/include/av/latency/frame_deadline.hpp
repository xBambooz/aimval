#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

namespace av {

// One phase-locked nanosecond schedule for the frame *start*, not a second
// independent limiter after the vendor wait. Late wakes cannot accumulate
// forever; a missed cadence rebases rather than sending a catch-up burst.
class FrameDeadline {
public:
    using Ns = std::uint64_t;
    static constexpr Ns second = 1'000'000'000ULL;

    constexpr void reset(unsigned fps) noexcept
    {
        period_ = fps ? second / fps + (second % fps != 0) : 0;
        next_ = last_ = 0;
        armed_ = false;
    }

    [[nodiscard]] constexpr Ns period() const noexcept { return period_; }
    [[nodiscard]] constexpr Ns last() const noexcept { return armed_ ? last_ : 0; }
    [[nodiscard]] constexpr bool armed() const noexcept { return armed_; }

    [[nodiscard]] constexpr Ns target(Ns now) const noexcept
    {
        return period_ && armed_ && now >= last_ ? next_ : now;
    }

    constexpr void complete(Ns now) noexcept
    {
        if (!period_) {
            last_ = now;
            armed_ = true;
            next_ = 0;
            return;
        }
        if (!armed_ || now < last_) {
            next_ = add(now, period_);
        } else {
            const Ns following = add(next_, period_);
            // At most one quarter of an interval may be recovered on the next
            // frame. Never replay missed deadlines after a hitch or focus swap.
            const Ns floor = add(now, period_ - period_ / 4);
            next_ = following < floor ? add(now, period_) : following;
        }
        last_ = now;
        armed_ = true;
    }

private:
    static constexpr Ns add(Ns a, Ns b) noexcept
    {
        return b > (std::numeric_limits<Ns>::max)() - a
            ? (std::numeric_limits<Ns>::max)() : a + b;
    }
    Ns period_{}, next_{}, last_{};
    bool armed_{};
};

[[nodiscard]] constexpr unsigned vendor_interval_us(unsigned fps) noexcept
{
    return fps ? 1'000'000U / fps + (1'000'000U % fps != 0) : 0;
}

// Choose a small foreground-only timer headroom. Adapt to measured wake
// overshoot but never spin for an unbounded part of the frame.
[[nodiscard]] constexpr std::uint64_t pacing_spin_ns(bool foreground,
    unsigned configured_us, std::uint64_t learned_ns, std::uint64_t period) noexcept
{
    if (!foreground || !period) return 0;
    const auto configured = static_cast<std::uint64_t>(configured_us) * 1000;
    return (std::min)((std::min)(period / 3, std::uint64_t{750'000}),
        (std::max)(configured, (std::max)(learned_ns, std::uint64_t{250'000})));
}

[[nodiscard]] constexpr std::uint64_t pacing_learn_ns(std::uint64_t old,
    std::uint64_t timer_overshoot) noexcept
{
    const auto wanted = (std::min)(std::uint64_t{750'000},
        (std::min)(timer_overshoot, std::uint64_t{625'000}) + 125'000);
    // React to late wakes quickly, recover the CPU budget gradually.
    return wanted >= old ? wanted : old - (old - wanted) / 16;
}

} // namespace av
