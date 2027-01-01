#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <optional>

namespace aimval {

struct MatchChatHistoryKey {
    int id{};
    bool global{};
    std::chrono::steady_clock::time_point received{};
    bool operator==(const MatchChatHistoryKey&) const = default;
};

class MatchChatHistoryScroll {
public:
    constexpr void wheel(int delta)
    {
        // Win32 sends signed multiples or fractions of WHEEL_DELTA.
        constexpr int limit = 120 * 80;
        wheel_ = std::clamp(wheel_ + std::clamp(delta, -limit, limit), -limit, limit);
    }

    template<class KeyAt>
    [[nodiscard]] constexpr std::size_t end(std::size_t count, KeyAt key_at)
    {
        constexpr int wheel_delta = 120;
        const auto step = wheel_ / wheel_delta;
        wheel_ %= wheel_delta;
        if (!count) {
            wheel_ = 0;
            anchor_.reset();
            return 0;
        }
        auto end = count;
        if (anchor_) {
            // Retain the last visible message even if either channel appends.
            // If the bounded log evicted it, use the oldest retained message.
            while (end > 1 && key_at(end - 1) != *anchor_) --end;
        }
        if (step > 0) end -= std::min(end - 1, static_cast<std::size_t>(step));
        if (step < 0) end += std::min(count - end, static_cast<std::size_t>(-step));
        if (end == count) anchor_.reset();
        else anchor_ = key_at(end - 1);
        return end;
    }

private:
    std::optional<MatchChatHistoryKey> anchor_;
    int wheel_{};
};

} // namespace aimval
