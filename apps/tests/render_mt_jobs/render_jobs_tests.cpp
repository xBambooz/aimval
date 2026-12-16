#include <av/render/render_mt/render_jobs.hpp>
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
int main() {
    for (unsigned w : {0u, 1u, 2u, 3u, 4u, 6u}) equality(w);
    failures();
    saturation();
    for (int repeat = 0; repeat < 20; ++repeat) {
        shutdown_active(0);
        shutdown_active(3);
    }
    std::cout << "Render jobs tests passed\n";
}
