// Standalone test of the same phase-locked clock used by Latency::sleep.
#include "av/latency/frame_deadline.hpp"
#include <cassert>
#include <cstdio>

int main()
{
    for (unsigned fps : {240u, 360u, 480u, 1000u}) {
        av::FrameDeadline clock;
        clock.reset(fps);
        std::uint64_t now = 5'000'000, first = now;
        clock.complete(now);
        const std::uint64_t over = fps == 1000 ? 200'000 : 400'000;
        for (unsigned i = 0; i < fps * 4; ++i) {
            const auto due = clock.target(now);
            assert(due > now && due - now >= clock.period() * 3 / 4);
            now = due + over;
            clock.complete(now);
        }
        assert(now - first >= 4'000'000'000ULL && now - first < 4'001'000'000ULL);
        std::printf("%u FPS: four-second synthetic schedule %.3f ms\n", fps, (now-first)/1e6);
    }
    av::FrameDeadline clock;
    clock.reset(480);
    std::uint64_t now = 100'000'000;
    assert(clock.target(now) == now);
    clock.complete(now);
    now = clock.target(now) + 10'000;
    assert(clock.target(now) <= now);
    clock.complete(now);
    now += 100'000'000;
    clock.complete(now);
    assert(clock.target(now) - now == clock.period());
    clock.reset(0);
    assert(clock.target(now) == now);
    static_assert(av::vendor_interval_us(240) == 4167);
    static_assert(av::vendor_interval_us(480) == 2084);
    static_assert(av::pacing_spin_ns(false, 500, 500'000, 2'083'334) == 0);
    static_assert(av::pacing_learn_ns(250'000, 400'000) == 525'000);
    std::puts("Frame deadline and timer guard PASS");
}
