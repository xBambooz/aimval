#include <av/render/render_mt/render_jobs.hpp>
#include <av/render/render_extent.hpp>
#include "../../../engine/render/src/map_occlusion_phases.hpp"
#include <array>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <numeric>
#include <vector>

using namespace av::render_mt;
#define CHECK(x) do { if (!(x)) { std::cerr << "Failed: " #x << " line " << __LINE__ << '\n'; std::abort(); } } while (false)

static void equality(unsigned workers) {
    RenderJobPool pool({workers, 3, 32, 7, 12, 256});
    std::array<std::byte*, 7> scratch{};
    for (std::size_t n : {0u, 1u, 11u, 13u, 127u, 1003u}) {
        for (int repeat = 0; repeat != 20; ++repeat) {
            std::vector<int> output(n, -1);
            std::vector<std::atomic<unsigned>> visits(n);
            for (auto& v : visits) v = 0;
            const auto m = pool.parallel_for(n, [&](const JobRange& r) {
                CHECK(r.lane <= workers);
                CHECK(r.scratch.size() == 256);
                auto*& previous = scratch[r.lane];
                if (previous) CHECK(previous == r.scratch.data());
                previous = r.scratch.data();
                r.scratch[0] = std::byte{42};
                for (auto i = r.begin; i < r.end; ++i) {
                    CHECK(visits[i].fetch_add(1) == 0);
                    output[i] = static_cast<int>(i * 3 + 7);
                }
            });
            CHECK(!m.cancelled && m.tasks == m.executed && m.tasks <= 32);
            CHECK(m.skipped == 0 && m.peak_queue_depth <= 3);
            CHECK(m.inline_tasks <= m.tasks);
            if (!workers || n <= 12) CHECK(m.inline_tasks == m.tasks);
            for (std::size_t i = 0; i < n; ++i) {
                CHECK(visits[i] == 1);
                CHECK(output[i] == static_cast<int>(i * 3 + 7));
            }
        }
    }
}
static void failures() {
    RenderJobPool pool({2, 2, 16, 1, 0, 8});
    bool caught = false;
    try { pool.parallel_for(16, [](const JobRange& r) {
        if (r.index == 1) throw std::runtime_error("expected");
    }); } catch (const std::runtime_error&) { caught = true; }
    CHECK(caught);
    caught = false;
    try { pool.parallel_for(16, [&](const JobRange&) {
        pool.parallel_for(1, [](const JobRange&) {});
    }); } catch (const std::logic_error&) { caught = true; }
    CHECK(caught);
    caught = false;
    try { pool.parallel_for(1, [&](const JobRange&) { pool.shutdown(); }); }
    catch (const std::logic_error&) { caught = true; }
    CHECK(caught);
    CHECK(pool.parallel_for(16, [](const JobRange&) {}).executed == 16);
    std::stop_source source;
    source.request_stop();
    auto m = pool.parallel_for(16, [](const JobRange&) { CHECK(false); }, source.get_token());
    CHECK(m.cancelled && m.executed == 0 && m.skipped == m.tasks);
    std::stop_source during;
    m = pool.parallel_for(16, [&](const JobRange&) { during.request_stop(); }, during.get_token());
    CHECK(m.cancelled && m.executed >= 1 && m.executed + m.skipped == m.tasks);
}
static void saturation() {
    RenderJobPool pool({1, 1, 64, 1, 0, 0});
    // Keep the worker occupied until the first caller callback. With capacity
    // one and at least four tasks, the caller must use saturation fallback.
    std::atomic<bool> caller_seen{false};
    auto m = pool.parallel_for(64, [&](const JobRange& r) {
        if (r.lane == 0) caller_seen.store(true, std::memory_order_release);
        else while (!caller_seen.load(std::memory_order_acquire)) std::this_thread::yield();
    });
    CHECK(m.peak_queue_depth == 1 && m.saturation_fallback > 0);
    CHECK(m.executed == 64 && m.inline_tasks > 0);
}
static void shutdown_active(unsigned workers) {
    RenderJobPool pool({workers, 2, 64, 1, 0, 0});
    std::latch entered(1);
    std::atomic<bool> first{true};
    JobMetrics m;
    std::thread owner([&] {
        m = pool.parallel_for(64, [&](const JobRange& r) {
            if (first.exchange(false)) entered.count_down();
            while (!r.stop_requested()) std::this_thread::yield();
        });
    });
    entered.wait();
    pool.shutdown();
    owner.join();
    CHECK(m.cancelled && m.executed >= 1 && m.executed + m.skipped == m.tasks);
    pool.shutdown();
    bool caught = false;
    try { pool.parallel_for(1, [](const JobRange&) {}); }
    catch (const std::logic_error&) { caught = true; }
    CHECK(caught);
}
static void worker_start() {
    static std::atomic<int> started{};
    {
        RenderJobPool pool({.workers = 3, .on_worker_start = [] { ++started; }});
    }
    CHECK(started == 3);
}
static void coherent_extent() {
    av::PublishedRenderExtent size;
    const av::RenderExtent first{1920, 1080}, second{2560, 1440};
    size.publish(first);
    std::atomic<bool> done{};
    std::thread writer([&] {
        for (int i = 0; i < 100000; ++i) size.publish(i % 2 ? first : second);
        done.store(true, std::memory_order_release);
    });
    do {
        const auto actual = size.read();
        CHECK(actual == first || actual == second);
    } while (!done.load(std::memory_order_acquire));
    writer.join();
    CHECK(size.read() == first);
}

static void occlusion_phase_failures(unsigned workers) {
    RenderJobPool pool({workers, 32, 64, 1, 1, 0});
    constexpr std::size_t parts = 8;
    for (unsigned fail = 0; fail <= 4; ++fail) {
        std::array<unsigned, parts> collected{}, rastered{}, tested{};
        bool counted = false, caught = false;
        try {
            av::map_detail::run_occlusion_phases(&pool, parts,
                [&](std::size_t part) {
                    if (fail == 1 && part == 2) throw std::runtime_error("collect injection");
                    collected[part] = 1;
                },
                [&] {
                    for (auto v : collected) CHECK(v == 1);
                    counted = true;
                    if (fail == 2) throw std::runtime_error("count injection");
                },
                [&](std::size_t band) {
                    CHECK(counted);
                    if (fail == 3 && band == 2) throw std::runtime_error("raster injection");
                    rastered[band] = 1;
                },
                [&](std::size_t part) {
                    for (auto v : rastered) CHECK(v == 1);
                    if (fail == 4 && part == 2) throw std::runtime_error("test injection");
                    tested[part] = 1;
                });
        } catch (const std::runtime_error&) { caught = true; }
        CHECK(caught == (fail != 0));
        if (fail == 0) {
            CHECK(counted);
            for (auto v : tested) CHECK(v == 1);
        }
        if (fail == 1) CHECK(!counted);
        if (fail == 1 || fail == 2) for (auto v : rastered) CHECK(v == 0);
        if (fail >= 1 && fail <= 3) for (auto v : tested) CHECK(v == 0);
        // A failed phase must drain its peers and release the scheduler.
        CHECK(pool.parallel_for(8, [](const JobRange&) {}).executed == 8);
    }
}

static void inline_fast_path() {
    for (unsigned workers : {0u, 3u}) {
        RenderJobPool pool({workers, 4, 16, 4, 32, 32});
        int called = 0;
        bool caught = false;
        try {
            pool.parallel_for(13, [&](const JobRange& r) {
                CHECK(r.lane == 0);
                CHECK(r.index == static_cast<std::size_t>(called++));
                if (r.index == 1) throw std::runtime_error("inline injection");
            });
        } catch (const std::runtime_error&) { caught = true; }
        // Exceptions still drain the remaining ranges before being rethrown.
        CHECK(caught && called == 4);
        auto m = pool.parallel_for(13, [](const JobRange& r) {
            CHECK(r.lane == 0 && r.scratch.size() == 32);
        });
        CHECK(m.tasks == 4 && m.executed == 4 && m.inline_tasks == 4);
        CHECK(m.peak_queue_depth == 0 && m.queue_ns == 0 && m.wait_ns == 0);
        CHECK(m.saturation_fallback == 0 && !m.cancelled && m.skipped == 0);

        std::stop_source stop;
        m = pool.parallel_for(13, [&](const JobRange&) { stop.request_stop(); }, stop.get_token());
        CHECK(m.cancelled && m.executed == 1 && m.skipped == 3 && m.inline_tasks == 4);
    }
    // Single-range groups never use a worker, even with no inline threshold.
    RenderJobPool pool({3, 4, 16, 64, 0, 32});
    auto m = pool.parallel_for(32, [](const JobRange& r) {
        CHECK(r.lane == 0 && r.begin == 0 && r.end == 32);
    });
    CHECK(m.executed == 1 && m.inline_tasks == 1 && m.peak_queue_depth == 0);
}

static void owner_range_reserved() {
    RenderJobPool pool({4, 16, 16, 1, 0, 32});
    for (int repeat = 0; repeat < 100; ++repeat) {
        const auto m = pool.parallel_for(2, [](const JobRange& r) {
            // The last range is never enqueued. Owner gets work even if all
            // workers wake immediately and are ready to steal.
            if (r.index == 1) CHECK(r.lane == 0);
        });
        CHECK(m.executed == 2 && m.tasks == 2 && m.inline_tasks >= 1);
        CHECK(m.peak_queue_depth <= 1 && m.saturation_fallback == 0);
    }
}

static void large_groups_keep_queue_policy() {
    // Hold workers before their first dequeue. With eight ranges and only
    // four workers the large-group path must enqueue all eight ranges,
    // then let the caller drain them using the original queue policy.
    static std::atomic<bool> release{false};
    RenderJobPool pool({.workers = 4, .queue_capacity = 16, .max_tasks = 16,
        .min_grain = 1, .inline_threshold = 0, .scratch_bytes = 0,
        .on_worker_start = [] {
            while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
        }});
    const auto m = pool.parallel_for(8, [](const JobRange& range) {
        CHECK(range.lane == 0);
    });
    release.store(true, std::memory_order_release);
    CHECK(m.tasks == 8 && m.executed == 8 && m.peak_queue_depth == 8);
    CHECK(m.inline_tasks == 8 && m.saturation_fallback == 0);
}

static void single_worker_keeps_queue_policy() {
    static std::atomic<bool> release{false};
    RenderJobPool pool({.workers = 1, .queue_capacity = 4, .max_tasks = 4,
        .min_grain = 1, .inline_threshold = 0, .scratch_bytes = 0,
        .on_worker_start = [] {
            while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
        }});
    const auto m = pool.parallel_for(2, [](const JobRange& range) {
        CHECK(range.lane == 0);
    });
    release.store(true, std::memory_order_release);
    CHECK(m.tasks == 2 && m.executed == 2 && m.peak_queue_depth == 2);
    CHECK(m.inline_tasks == 2 && m.saturation_fallback == 0);
}

int main() {
    single_worker_keeps_queue_policy();
    inline_fast_path();
    owner_range_reserved();
    large_groups_keep_queue_policy();
    coherent_extent();
    for (unsigned workers : {0u, 1u, 3u}) occlusion_phase_failures(workers);
    worker_start();
    for (unsigned w : {0u, 1u, 2u, 3u, 4u, 6u}) equality(w);
    failures();
    saturation();
    for (int repeat = 0; repeat < 20; ++repeat) {
        shutdown_active(0);
        shutdown_active(3);
    }
    std::cout << "Render jobs tests passed\n";
}
