#pragma once
#include <cstddef>

namespace av {
// Number of actual admitted CPU frame objects not yet completed by draw.
// Frame IDs can be sparse; subtracting IDs is not a queue-size measurement.
// The swapchain and GPU have their own independent queues.
[[nodiscard]] constexpr std::size_t cpu_frame_backlog(std::size_t pending,
                                                      bool executing) noexcept
{
    return pending + static_cast<std::size_t>(executing);
}

// Access under the existing render queue mutex, or after joining the worker.
struct CpuFrameBacklog {
    std::size_t peak{};
    constexpr void observe(std::size_t pending, bool executing) noexcept
    {
        const auto count = cpu_frame_backlog(pending, executing);
        if (count > peak) peak = count;
    }
};
}
