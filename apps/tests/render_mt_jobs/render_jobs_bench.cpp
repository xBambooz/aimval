#include <av/render/render_mt/render_jobs.hpp>
#include <iostream>
#include <string_view>
#include <vector>

using namespace av::render_mt;
// Same harness can be compiled against an older render_jobs.hpp to make an
// apples-to-apples scheduler comparison without instrumenting production.
static int dispatch_bench() {
    using Clock = std::chrono::steady_clock;
    std::cout << "profile,workers,items,iterations,wall_ns,service_ns,queue_ns,wait_ns,"
                 "tasks,inline,fallback,checksum\n";
    for (unsigned workers : {0u, 1u, 2u, 4u, 6u}) {
        for (bool visibility : {false, true}) {
            const auto grain = visibility ? 256u : 1u;
            const auto threshold = visibility ? 512u : 1u;
            RenderJobPool pool({workers, 32, 64, grain, threshold, 4096});
            const auto run = [&](std::size_t items, unsigned iterations) {
                std::vector<std::uint64_t> output(items);
                unsigned seed = 0;
                auto work = [&](const JobRange& range) {
                    for (auto i = range.begin; i < range.end; ++i) {
                        std::uint64_t x = i + seed + 1;
                        // Cheap work makes dispatch costs visible. This is not animation
                        // evaluation or a scene visibility similarity claim.
                        for (unsigned j = 0; j < 8; ++j)
                            x = (x ^ (x >> 11)) * 0x9e3779b97f4a7c15ULL;
                        output[i] = x;
                    }
                };
                for (unsigned i = 0; i < 100; ++i) pool.parallel_for(items, work);
                JobMetrics total;
                const auto start = Clock::now();
                for (; seed < iterations; ++seed) {
                    const auto m = pool.parallel_for(items, work);
                    total.tasks += m.tasks;
                    total.service_ns += m.service_ns;
                    total.queue_ns += m.queue_ns;
                    total.wait_ns += m.wait_ns;
                    total.inline_tasks += m.inline_tasks;
                    total.saturation_fallback += m.saturation_fallback;
                }
                const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    Clock::now() - start).count();
                std::uint64_t checksum = 0;
                for (auto value : output) checksum += value;
                std::cout << (visibility ? "visibility-like" : "pose-like") << ',' << workers
                          << ',' << items << ',' << iterations << ',' << elapsed << ','
                          << total.service_ns << ',' << total.queue_ns << ',' << total.wait_ns
                          << ',' << total.tasks << ',' << total.inline_tasks << ','
                          << total.saturation_fallback << ',' << checksum << '\n';
            };
            if (visibility) {
                run(256, 3000);
                run(1024, 1500);
                run(8192, 300);
            } else {
                run(1, 10000);
                run(2, 10000);
                run(8, 4000);
                run(64, 1000);
            }
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--dispatch") return dispatch_bench();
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
