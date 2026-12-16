#include "frame_report.hpp"
#include "frame_profile.hpp"
#include "client.hpp"
#include "av/input/raw_input.hpp"
#include "av/render/d3d11_renderer.hpp"
#include "av/render/map_profiler.hpp"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace aimval {
using av::FrameStep;
using av::ReflexMode;

constexpr auto step_names = std::to_array({
    "sleep", "simulation_start", "pump_messages", "input_sample", "drain", "apply_look",
    "advance", "fire", "trigger_flash", "simulation_end", "render_submit_start", "render",
    "render_submit_end", "present_start", "present", "present_end",
});
static_assert(step_names.size() == av::FrameTrace::step_count);

nlohmann::json pass_timings(const av::MapGpuProfiler& profiler, const Results& results)
{
    auto table = nlohmann::json::object();
    const double frame_count = static_cast<double>(profiler.samples().size());
    const auto add = [&](const char* name, std::vector<double> values, double frames = 0) {
        std::ranges::sort(values);
        const auto percentile = [&](double fraction) {
            const auto rank = static_cast<std::size_t>(std::ceil(fraction * values.size()));
            return values[rank - 1];
        };
        table[name] = {{"samples", values.size()}};
        if (!values.empty()) {
            table[name]["p50_ms"] = percentile(.5);
            table[name]["p99_ms"] = percentile(.99);
            if (frames > 0) {
                // Cost per frame over all frames, counting frames where the pass did not run.
                table[name]["mean_ms"] = std::accumulate(values.begin(), values.end(), 0.0) / frames;
            }
        }
    };
    for (unsigned i = 0; i < av::map_pass_count; ++i) {
        std::vector<double> values;
        for (const auto& sample : profiler.samples()) {
            if (sample.pass_ms[i] >= 0) values.push_back(sample.pass_ms[i]);
        }
        add(av::map_pass_name(static_cast<av::MapPass>(i)), std::move(values), frame_count);
    }
    std::vector<double> spans;
    for (const auto& sample : profiler.samples()) spans.push_back(sample.span_ms);
    add("gpu_frame", std::move(spans), frame_count);
    const auto cpu = [&](const char* name, FrameStep first, FrameStep last) {
        std::vector<double> values;
        const auto keep = std::min<std::uint64_t>({results.window, results.frames,
                                                  results.ring.size()});
        for (auto i = results.frames - keep; i < results.frames; ++i) {
            const auto& trace = results.ring[i % results.ring.size()].trace;
            std::uint64_t start = 0, end = 0;
            for (unsigned j = 0; j < trace.size; ++j) {
                if (trace.entries[j].step == first) start = trace.entries[j].time_ns;
                if (trace.entries[j].step == last) end = trace.entries[j].time_ns;
            }
            if (start && end >= start) values.push_back((end - start) / 1'000'000.0);
        }
        add(name, std::move(values));
    };
    cpu("sim", FrameStep::simulation_start, FrameStep::simulation_end);
    cpu("submit", FrameStep::render_submit_start, FrameStep::render_submit_end);
    cpu("present", FrameStep::present_start, FrameStep::present_end);
    add("total", std::vector<double>(results.recent_ms.begin(), results.recent_ms.end()));
    return table;
}

static nlohmann::json baseline_report(const Results& results)
{
    const auto metric = [](BaselineSpans::Metric v) -> nlohmann::json {
        return v ? nlohmann::json(*v) : nlohmann::json(nullptr);
    };
    auto records = nlohmann::json::array();
    std::vector<double> valid;
    for (const auto& row : results.baseline) {
        const auto span = [&](FrameStep a, FrameStep b) -> nlohmann::json {
            std::optional<std::uint64_t> start, end;
            for (unsigned i = 0; i < row.trace.size; ++i) {
                const auto& e = row.trace.entries[i];
                if (e.step == a) start = e.time_ns;
                if (e.step == b) end = e.time_ns;
            }
            if (!start || !end || *end < *start) return nullptr;
            return *end - *start;
        };
        const char* invalid = !row.visible ? "not_presented" :
            !row.marker_order_ok ? "marker_order" :
            !row.interval_ms ? "missing_previous_present" :
            !std::isfinite(*row.interval_ms) || *row.interval_ms <= 0 ? "invalid_interval" : nullptr;
        if (!invalid) valid.push_back(*row.interval_ms);
        const auto& s = row.spans;
        auto steps = nlohmann::json::array();
        for (unsigned i = 0; i < row.trace.size; ++i) {
            const auto& e = row.trace.entries[i];
            steps.push_back({step_names[static_cast<unsigned>(e.step)], e.thread, e.time_ns});
        }
        records.push_back({
            {"frame_id", row.id}, {"frame_time_ms", row.interval_ms ?
                nlohmann::json(*row.interval_ms) : nlohmann::json(nullptr)},
            {"invalid_reason", invalid ? nlohmann::json(invalid) : nlohmann::json(nullptr)},
            {"simulation_ns", span(FrameStep::simulation_start, FrameStep::simulation_end)},
            {"input_ns", span(FrameStep::input_sample, FrameStep::apply_look)},
            {"submission_ns", span(FrameStep::render_submit_start, FrameStep::render_submit_end)},
            {"present_ns", span(FrameStep::present_start, FrameStep::present_end)},
            {"slot_wait_ns", metric(s.slot_wait_ns)}, {"dxgi_wait_ns", metric(s.dxgi_wait_ns)},
            {"queue_wait_ns", metric(s.queue_wait_ns)}, {"prepare_ns", metric(s.prepare_ns)},
            {"scene_ns", metric(s.scene_ns)}, {"viewmodel_ns", metric(s.viewmodel_ns)},
            {"finish_ns", metric(s.finish_ns)}, {"ui_ns", metric(s.ui_ns)},
            {"post_present_ns", metric(s.post_present_ns)},
            {"visible_batches", metric(s.visible_batches)},
            {"worker_cpu_ns", nullptr}, {"gpu_ns", nullptr}, {"gpu_validity", "not_available"},
            {"draw_calls", nullptr}, {"material_changes", nullptr}, {"allocations", nullptr},
            {"allocation_bytes", nullptr}, {"queue_depth", nullptr},
            {"steps", std::move(steps)}
        });
    }
    const auto summary = av::summarize_frame_times(valid);
    nlohmann::json metrics = nullptr;
    if (summary.valid) metrics = {
        {"median_ms", summary.p50_ms}, {"p95_ms", summary.p95_ms},
        {"p99_ms", summary.p99_ms}, {"p99_9_ms", summary.p99_9_ms},
        {"mean_ms", summary.mean_ms}, {"mean_fps", summary.native_fps},
        {"one_percent_low_fps", summary.one_percent_low_fps}
    };
    return {{"schema_version", 1}, {"kind", "native_capture_unverified"},
            {"capacity", Results::baseline_capacity}, {"dropped_records", results.baseline_dropped},
            {"valid_frames", valid.size()}, {"invalid_frames", records.size() - valid.size()},
            {"summary_all_frames", std::move(metrics)}, {"frames", std::move(records)}};
}

static const char* mode_name(ReflexMode mode)
{
    switch (mode) {
    case ReflexMode::on: return "on";
    case ReflexMode::boost: return "boost";
    default: return "off";
    }
}

nlohmann::json make_report(Results& results, const Options& options, const Settings& settings,
                          const av::Latency& latency, const av::D3D11Renderer& renderer,
                          unsigned cap, const av::RawInput& input)
{
    std::ranges::sort(results.times_ms);
    const auto percentile = [&](double fraction) {
        const auto& times = results.times_ms;
        if (times.empty()) {
            return 0.0;
        }
        const auto rank = static_cast<std::size_t>(std::ceil(fraction * times.size()));
        return times[rank - 1];
    };

    const auto stats = latency.stats();
    nlohmann::json report = {
        {"pipeline", options.threaded ? "valorant" : "lowest"},
        {"lag", options.threaded ? settings.lag : 0},
        {"frames", results.frames},
        {"frame_time_ms", {{"p50", percentile(0.5)}, {"p99", percentile(0.99)},
                           {"p99_9", percentile(0.999)}}},
        {"marker_order_ok", results.frames != 0 && results.bad_order == 0},
        {"bad_order_frames", results.bad_order},
        {"present", {{"tearing", renderer.tearing() && !options.vsync},
                     {"sync_interval", options.vsync ? 1 : 0},
                     {"buffer_width", renderer.width()}, {"buffer_height", renderer.height()},
                     {"stretched", options.stretched}, {"borderless", options.window.borderless}}},
        {"reflex", {
            {"requested", mode_name(options.reflex)},
            {"effective", mode_name(latency.effective_mode())},
            {"available", latency.available()}, {"cap_fps", cap},
            {"driver_interval_us", latency.driver_interval_us()},
            {"set_mode_status", latency.mode_status()}, {"driver_reports", stats.frames},
            {"get_latency_status", stats.report_status}, {"app_called_sleep", stats.driver_sleep},
            {"marker_errors", latency.marker_errors()}, {"sleep_errors", latency.sleep_errors()},
            {"last_marker_error", latency.last_marker_error()},
            // Kept under the old name for existing reports. It averages the driver frame
            // reports from SIMULATION_START to the end of GPU rendering, so it is not NVIDIA's
            // PC Latency (which needs the PCL stream) and not click-to-photon.
            {"pc_latency_ms", stats.pc_ms}, {"simulation_start_to_gpu_end_ms", stats.pc_ms},
            {"simulation_ms", stats.simulation_ms},
            {"render_submit_ms", stats.render_submit_ms}, {"present_ms", stats.present_ms},
            {"gpu_render_ms", stats.gpu_ms},
        }},
    };
    {
        const auto& counters = input.stats();
        const auto age = input.age_summary();
        report["input"] = {
            {"retrieval", input.standard_retrieval() ? "wm_input_diagnostic" : "buffered"},
            {"reports", counters.reports}, {"mouse_reports", counters.mouse_reports},
            {"batches", counters.batches}, {"max_batch", counters.max_batch},
            {"counts_abs_x", counters.counts_x}, {"counts_abs_y", counters.counts_y},
            {"events", counters.events}, {"merged_motion", counters.merged_motion},
            {"overflow_merges", counters.overflow_merges},
            {"max_events_in_sample", counters.max_events_in_sample},
            {"absolute_ignored", counters.absolute_ignored},
            {"discarded_reports", counters.discarded_reports},
            {"buffer_grows", counters.buffer_grows}, {"api_errors", counters.api_errors},
            {"fallback_drains", counters.fallback_drains},
            {"last_error_code", counters.last_error_code},
            {"smooth_aim", input.smooth_aim()},
            // Retrieval time to the end of the drain, from QueryPerformanceCounter. Only filled
            // with AIMVAL_INPUT_DIAGNOSTICS set. Windows gives no hardware time, so this is
            // not input-to-photon.
            {"observation_age_ms", {{"samples", age.samples}, {"p50", age.p50_ms},
                                    {"p95", age.p95_ms}, {"p99", age.p99_ms}, {"max", age.max_ms}}},
        };
    }
    if (options.smoke || options.latency_report) {
        auto history = nlohmann::json::array();
        const auto keep = std::min<std::uint64_t>(settings.trace_frames, results.frames);
        for (auto i = results.frames - keep; i < results.frames; ++i) {
            const auto& frame = results.ring[i % results.ring.size()];
            auto trace = nlohmann::json::array();
            for (unsigned j = 0; j < frame.trace.size; ++j) {
                const auto& entry = frame.trace.entries[j];
                trace.push_back({step_names[static_cast<unsigned>(entry.step)],
                                 entry.thread, entry.time_ns});
            }
            history.push_back({{"id", frame.id}, {"steps", std::move(trace)}});
        }
        report["trace"] = std::move(history);
    }
    if (results.baseline_enabled) report["render_baseline"] = baseline_report(results);
    return report;
}

}
