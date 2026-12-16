#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <vector>

#ifdef AIMVAL_TRACY
#include <tracy/Tracy.hpp>
#define AV_TRACY_ZONE(name) ZoneScopedN(name)
#define AV_TRACY_FRAME_MARK() FrameMark
#define AV_TRACY_FRAME_MARK_NAMED(name) FrameMarkNamed(name)
#define AV_TRACY_SET_THREAD_NAME(name) tracy::SetThreadName(name)
#else
#define AV_TRACY_ZONE(name) ((void)0)
#define AV_TRACY_FRAME_MARK() ((void)0)
#define AV_TRACY_FRAME_MARK_NAMED(name) ((void)0)
#define AV_TRACY_SET_THREAD_NAME(name) ((void)0)
#endif

namespace av {

// Deterministic summary of frame times in milliseconds for baseline and regression checks.
struct FrameTimingSummary {
    bool valid{false};
    std::size_t samples{};
    double p50_ms{};
    double p95_ms{};
    double p99_ms{};
    double p99_9_ms{};
    double worst_ms{};
    double mean_ms{};
    double native_fps{};
    double one_percent_low_fps{};
};

// Summarizes positive, finite frame times; returns valid=false on empty or invalid input.
[[nodiscard]] inline FrameTimingSummary summarize_frame_times(std::span<const double> frame_times_ms)
{
    if (frame_times_ms.empty()) {
        return {};
    }
    std::vector<double> sorted;
    sorted.reserve(frame_times_ms.size());
    double total = 0.0;
    for (const double value : frame_times_ms) {
        if (!std::isfinite(value) || value <= 0.0) {
            return {};
        }
        sorted.push_back(value);
        total += value;
    }
    std::ranges::sort(sorted);

    const auto percentile = [&](double fraction) {
        const auto rank =
            static_cast<std::size_t>(std::ceil(fraction * static_cast<double>(sorted.size())));
        const auto index = std::min(sorted.size() - 1, rank == 0 ? std::size_t{0} : rank - 1);
        return sorted[index];
    };

    const std::size_t count = sorted.size();
    const std::size_t mid = count / 2;
    const double median_ms =
        (count % 2 != 0) ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2.0;
    const std::size_t slow_count = std::max<std::size_t>(
        1, static_cast<std::size_t>(std::ceil(0.01 * static_cast<double>(count))));
    double slow_total = 0.0;
    for (std::size_t i = count - slow_count; i < count; ++i) {
        slow_total += sorted[i];
    }
    const double mean_ms = total / static_cast<double>(count);
    const double slow_mean_ms = slow_total / static_cast<double>(slow_count);

    FrameTimingSummary summary;
    summary.valid = true;
    summary.samples = count;
    summary.p50_ms = median_ms;
    summary.p95_ms = percentile(0.95);
    summary.p99_ms = percentile(0.99);
    summary.p99_9_ms = percentile(0.999);
    summary.worst_ms = sorted.back();
    summary.mean_ms = mean_ms;
    summary.native_fps = 1000.0 / mean_ms;
    summary.one_percent_low_fps = 1000.0 / slow_mean_ms;
    return summary;
}

// Validated per-run benchmark metrics separating wall-clock FPS from CPU draw and GPU span 1% lows.
struct BenchmarkRunSummary {
    double fps{};
    FrameTimingSummary cpu{};
    FrameTimingSummary gpu{};
};

// Validates benchmark run inputs and throws std::runtime_error before any JSON serialization.
[[nodiscard]] inline BenchmarkRunSummary summarize_benchmark_run(
    unsigned frames, double elapsed_ms, std::span<const double> cpu_frames_ms,
    std::span<const double> gpu_frames_ms)
{
    if (frames == 0) {
        throw std::runtime_error("Benchmark run frame count must be positive");
    }
    if (!std::isfinite(elapsed_ms) || elapsed_ms <= 0.0) {
        throw std::runtime_error("Benchmark run elapsed time must be positive and finite");
    }
    if (gpu_frames_ms.empty()) {
        throw std::runtime_error("GPU pass profiler produced no samples");
    }
    const auto cpu = summarize_frame_times(cpu_frames_ms);
    if (!cpu.valid) {
        throw std::runtime_error("CPU frame timing summary is invalid");
    }
    const auto gpu = summarize_frame_times(gpu_frames_ms);
    if (!gpu.valid) {
        throw std::runtime_error("GPU frame timing summary is invalid");
    }
    return BenchmarkRunSummary{
        .fps = static_cast<double>(frames) * 1000.0 / elapsed_ms,
        .cpu = cpu,
        .gpu = gpu,
    };
}

} // namespace av
