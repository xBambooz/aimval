#include <av/render/render_mt/render_jobs.hpp>
#include <iostream>
#include <vector>

using namespace av::render_mt;
int main() {
    using Clock = std::chrono::steady_clock;
    std::cout << "Synthetic CPU work only; not engine FPS or latency\n";
    std::cout << "workers,items,iterations,wall_ns,tasks,peak_queue,service_ns,queue_ns,wait_ns,inline,fallback,checksum\n";
    for (unsigned workers : {0u, 1u, 2u, 3u, 4u, 6u}) {
        RenderJobPool pool({workers, 32, 64, 64, 128, 4096});
        for (std::size_t items : {32u, 512u, 8192u, 65536u}) {
            std::vector<std::uint64_t> out(items);
            constexpr int iterations = 100;
            auto work = [&](const JobRange& r) {
                for (auto i = r.begin; i < r.end; ++i) {
                    std::uint64_t x = i + 1;
                    for (int j = 0; j < 64; ++j) x = (x ^ (x >> 11)) * 0x9e3779b97f4a7c15ULL;
                    out[i] = x;
                }
            };
            pool.parallel_for(items, work);
            JobMetrics total;
            auto start = Clock::now();
            for (int i = 0; i < iterations; ++i) {
                auto m = pool.parallel_for(items, work);
                total.tasks += m.tasks;
                total.peak_queue_depth = std::max(total.peak_queue_depth, m.peak_queue_depth);
                total.service_ns += m.service_ns;
                total.queue_ns += m.queue_ns;
                total.wait_ns += m.wait_ns;
                total.inline_tasks += m.inline_tasks;
                total.saturation_fallback += m.saturation_fallback;
            }
            auto wall = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
            std::uint64_t checksum = 0;
            for (auto x : out) checksum += x;
            std::cout << workers << ',' << items << ',' << iterations << ',' << wall << ','
                      << total.tasks << ',' << total.peak_queue_depth << ',' << total.service_ns << ','
                      << total.queue_ns << ',' << total.wait_ns << ',' << total.inline_tasks << ','
                      << total.saturation_fallback << ',' << checksum << '\n';
        }
    }
}
