#pragma once

#include "av/render/render_mt/contracts.hpp"
#include "av/render/render_mt/config.hpp"

namespace av::render_mt {

// All durations are nanoseconds; absent != measured zero. GPU timestamps
// require a complete, non-disjoint query interval; never block for results.
using Metric = std::optional<std::uint64_t>;
enum class GpuValidity { not_available, pending, valid, disjoint, device_lost };
struct WorkSample {
    std::string name;
    Metric cpu_ns, worker_wait_ns, worker_queue_ns, allocations, allocation_bytes;
    Metric draws, material_changes, visible, pvs_hidden, frustum_hidden;
};
struct FrameMetrics {
    static constexpr unsigned schema_version = 1;
    FrameKey key{};
    Resolution config{};
    std::string build_sha, hardware, driver;
    Metric simulation_ns, input_ns, slot_wait_ns, queue_wait_ns;
    Metric submission_ns, present_ns, gpu_ns;
    GpuValidity gpu_validity{GpuValidity::not_available};
    Metric allocations, allocation_bytes, draws, material_changes;
    Metric visible, pvs_hidden, frustum_hidden;
    std::vector<WorkSample> passes, worker_groups;
};
[[nodiscard]] inline std::string metric_text(Metric value) {
    return value ? std::to_string(*value) : "not_available";
}
[[nodiscard]] inline Metric usable_gpu_time(const FrameMetrics& frame) noexcept {
    return frame.gpu_validity == GpuValidity::valid ? frame.gpu_ns : std::nullopt;
}
} // namespace av::render_mt
