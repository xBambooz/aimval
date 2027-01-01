#pragma once

#include "av/render/render_mt/render_jobs.hpp"
#include <stdexcept>

namespace av::map_detail {

// Synchronous owner-side barriers between independent phases. A thrown
// callback is drained/rethrown by RenderJobPool; no worker waits for an
// increment that a failed peer can never publish. A cancelled phase cannot
// advance to consumers of partial output.
template<class Collect, class Count, class Rasterize, class Test>
void run_occlusion_phases(render_mt::RenderJobPool* jobs, std::size_t parts,
                           const Collect& collect, const Count& count,
                           const Rasterize& rasterize, const Test& test)
{
    const auto phase = [&](const auto& work) {
        if (!jobs) {
            for (std::size_t i = 0; i < parts; ++i) work(i);
            return;
        }
        const auto metrics = jobs->parallel_for(parts, [&](const auto& range) {
            for (auto i = range.begin; i < range.end; ++i) {
                if (range.stop_requested()) return;
                work(i);
            }
        });
        if (metrics.cancelled) throw std::runtime_error("occlusion phase cancelled");
    };
    phase(collect);
    count();
    phase(rasterize);
    phase(test);
}

} // namespace av::map_detail
