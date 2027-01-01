#pragma once

#include "av/core/clock.hpp"
#include "av/latency/latency.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <optional>
#include <cstdint>
#include <vector>
#include <utility>
#include <nlohmann/json_fwd.hpp>

namespace av {
class D3D11Renderer;
class MapGpuProfiler;
class RawInput;
}

namespace aimval {
struct Options;
struct Settings;

// These are wall-clock spans on the thread executing the named section.
// Missing spans remain null, not zero. No GPU or worker duration is inferred.
struct BaselineSpans {
    using Metric = std::optional<std::uint64_t>;
    struct Camera {
        float yaw, pitch;
        std::array<float, 3> eye;
    };
    struct Display {
        std::int32_t status;
        unsigned last_present_id, present_count, present_refresh, sync_refresh;
        std::int64_t sync_qpc;
        int composition_mode;
    };
    std::optional<Camera> camera;
    std::optional<double> camera_alpha;
    std::optional<Display> display;
    std::optional<std::int32_t> present_result;
    Metric scene_target_ns, slot_wait_ns, dxgi_wait_ns, queue_wait_ns, prepare_ns, scene_ns,
        viewmodel_ns, finish_ns, ui_ns, post_present_ns, visible_batches;
    Metric post_depth_copy_count, post_depth_copy_bytes, post_depth_direct_count,
        post_depth_direct_bytes, post_depth_borrowed_count, post_direct_resolve_count;
    Metric map_shader_local_lights, map_shader_unlayered_eligible,
        map_shader_unlayered_draws, map_shader_standard_draws,
        map_shader_arena_draws, map_shader_general_draws;
};

// Reads the clock only for enabled capture. Each output belongs to the Frame.
class BaselineScope {
public:
    explicit BaselineScope(BaselineSpans::Metric* out) noexcept
        : out_(out), start_(out ? av::monotonic_ns() : 0) {}
    ~BaselineScope() {
        if (out_) *out_ = av::monotonic_ns() - start_;
    }
    BaselineScope(const BaselineScope&) = delete;
    BaselineScope& operator=(const BaselineScope&) = delete;
private:
    BaselineSpans::Metric* out_;
    std::uint64_t start_;
};

// Written only by the presenting thread. Read the final report after flush.
struct Results {
    explicit Results(unsigned size, bool baseline_enabled = false)
        : baseline_enabled(baseline_enabled), ring(size) {
        if (baseline_enabled) baseline.reserve(baseline_capacity);
    }
    static constexpr std::size_t baseline_capacity = 65536;
    const bool baseline_enabled;
    struct BaselineRecord {
        std::uint64_t id{};
        av::FrameTrace trace;
        BaselineSpans spans;
        std::optional<double> interval_ms;
        bool visible{}, marker_order_ok{};
    };
    std::vector<BaselineRecord> baseline;
    std::uint64_t baseline_dropped{}, baseline_previous_id{};
    bool baseline_previous_visible{};

    // Called on the presenting owner after Present/post-Present. Keep an initial
    // contiguous capture, not a silently overwritten history. Fail comparison if full.
    void capture_baseline(std::uint64_t id, const av::FrameTrace& trace,
                          const BaselineSpans& spans, bool threaded, bool visible)
    {
        if (!baseline_enabled) return;
        if (baseline.size() == baseline_capacity) {
            ++baseline_dropped;
            return;
        }
        const bool consecutive = baseline_previous_visible && id > 0 &&
            baseline_previous_id == id - 1;
        BaselineRecord record{id, trace, spans, std::nullopt, visible, trace.valid(threaded)};
        if (visible && consecutive && last_frame_ms > 0)
            record.interval_ms = last_frame_ms;
        baseline.push_back(std::move(record));
        baseline_previous_id = id;
        baseline_previous_visible = visible;
    }
    struct Record {
        std::uint64_t id{};
        av::FrameTrace trace;
    };
    std::vector<Record> ring;
    std::vector<double> times_ms;
    std::deque<double> recent_ms;
    // Frames the pass table and total cover. The live overlay keeps 240, perf runs widen it.
    unsigned window{240};
    std::uint64_t frames{};
    std::uint64_t last_present_ns{};
    std::uint64_t bad_order{};
    double last_frame_ms{};

    void add(std::uint64_t id, const av::FrameTrace& trace, bool threaded, bool collect, bool profile)
    {
        if (!trace.valid(threaded)) {
            ++bad_order;
        }
        const auto now = av::monotonic_ns();
        if (last_present_ns) {
            last_frame_ms = static_cast<double>(now - last_present_ns) / 1'000'000.0;
            if (profile) {
                recent_ms.push_back(last_frame_ms);
                if (recent_ms.size() > window) recent_ms.pop_front();
            } else {
                recent_ms.clear();
            }
            if (collect) {
                times_ms.push_back(last_frame_ms);
            }
        }
        last_present_ns = now;
        auto& recorded = ring[frames % ring.size()];
        recorded.id = id;
        recorded.trace = trace;
        ++frames;
    }
};

inline const char* baseline_invalid_reason(const Results::BaselineRecord& row)
{
    if (!row.visible) return "not_presented";
    if (!row.marker_order_ok) return "marker_order";
    if (!row.interval_ms) return "missing_previous_present";
    if (!std::isfinite(*row.interval_ms) || *row.interval_ms <= 0) return "invalid_interval";
    return nullptr;
}

// Only called during report generation. The caller supplies valid records.
inline void rank_baseline_spikes(std::vector<const Results::BaselineRecord*>& records)
{
    const auto count = std::min<std::size_t>(20, records.size());
    std::partial_sort(records.begin(), records.begin() + count, records.end(),
        [](const auto* a, const auto* b) {
            if (a->interval_ms != b->interval_ms) return a->interval_ms > b->interval_ms;
            return a->id < b->id;
        });
    records.resize(count);
}

nlohmann::json pass_timings(const av::MapGpuProfiler& profiler, const Results& results);
nlohmann::json make_report(Results& results, const Options& options, const Settings& settings,
                          const av::Latency& latency, const av::D3D11Renderer& renderer,
                          unsigned cap, const av::RawInput& input);
}
