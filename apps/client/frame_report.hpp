#pragma once

#include "av/core/clock.hpp"
#include "av/latency/latency.hpp"
#include <deque>
#include <vector>
#include <nlohmann/json_fwd.hpp>

namespace av {
class D3D11Renderer;
class MapGpuProfiler;
class RawInput;
}

namespace aimval {
struct Options;
struct Settings;

// Written only by the presenting thread. Read the final report after flush.
struct Results {
    explicit Results(unsigned size) : ring(size) {}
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

nlohmann::json pass_timings(const av::MapGpuProfiler& profiler, const Results& results);
nlohmann::json make_report(Results& results, const Options& options, const Settings& settings,
                          const av::Latency& latency, const av::D3D11Renderer& renderer,
                          unsigned cap, const av::RawInput& input);
}
