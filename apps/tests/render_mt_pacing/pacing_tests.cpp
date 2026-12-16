#include "av/latency/latency.hpp"
#include "av/latency/cpu_frame_backlog.hpp"
#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace {
void check(bool condition, const char* what)
{
    if (!condition) {
        std::cerr << what << '\n';
        std::exit(1);
    }
}

// Fake producer/owner events use the actual FrameTrace validator. No driver,
// real input, Present, or measured timing is simulated by this test.
av::FrameTrace trace(bool threaded, bool flash)
{
    av::FrameTrace t;
    for (unsigned i = 0; i < av::FrameTrace::step_count; ++i) {
        const auto step = static_cast<av::FrameStep>(i);
        if (!flash && step == av::FrameStep::trigger_flash) continue;
        t.entries[t.size++] = {step,
            threaded && step >= av::FrameStep::render_submit_start ? 2u : 1u,
            100u + i};
    }
    return t;
}
}

int main()
{
    for (const bool threaded : {false, true}) {
        for (const bool flash : {false, true}) {
            auto t = trace(threaded, flash);
            check(t.valid(threaded), "valid marker sequence rejected");
            check(!t.valid(!threaded), "incorrect owner accepted");
            auto bad = t;
            bad.entries[2].step = bad.entries[1].step;
            check(!bad.valid(threaded), "duplicate marker accepted");
            bad = t;
            --bad.size;
            check(!bad.valid(threaded), "missing present end accepted");
            bad = t;
            bad.entries[3].time_ns = 1;
            check(!bad.valid(threaded), "nonmonotonic timestamp accepted");
            bad = t;
            bad.entries[3].thread = 0;
            check(!bad.valid(threaded), "unknown input owner accepted");
            bad = t;
            ++bad.size;
            check(!bad.valid(threaded), "extra event accepted");
        }
    }

    av::CpuFrameBacklog backlog;
    check(av::cpu_frame_backlog(0, false) == 0, "idle backlog");
    backlog.observe(1, false);
    check(backlog.peak == 1, "one admitted frame");
    backlog.observe(0, true);
    check(av::cpu_frame_backlog(0, true) == 1 && backlog.peak == 1,
          "dequeue must not lose executing frame");
    backlog.observe(1, true);
    check(backlog.peak == 2, "queued plus executing frame");
    backlog.observe(0, false);
    check(backlog.peak == 2, "drain retains peak");
}
