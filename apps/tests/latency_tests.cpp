#include "av/core/clock.hpp"
#include "av/latency/latency.hpp"
#include "../client/client.hpp"

#include <doctest/doctest.h>

TEST_CASE("Launch video defaults honor a saved cap and a missing monitor")
{
    aimval::PlayerSettings saved;
    saved.monitor = 3;
    saved.borderless = false;
    saved.threaded = false;
    saved.cap = 0;
    saved.reflex = 2;
    saved.vsync = true;
    aimval::Options options;
    options.apply_saved_video(saved, 2);
    CHECK(options.window.monitor == 1u);
    CHECK_FALSE(options.window.borderless);
    CHECK_FALSE(options.threaded);
    CHECK(options.cap_fps == 0u);
    CHECK(options.reflex == av::ReflexMode::boost);
    CHECK(options.vsync);

    saved.cap = 480;
    aimval::Options custom;
    custom.apply_saved_video(saved, 3);
    CHECK(custom.window.monitor == 3u);
    CHECK(custom.cap_fps == 480u);
}

TEST_CASE("Explicit session options beat saved video defaults, including unlimited FPS")
{
    aimval::PlayerSettings saved;
    saved.monitor = 1;
    saved.borderless = true;
    saved.threaded = false;
    saved.cap = 144;
    saved.reflex = 2;
    saved.vsync = false;
    aimval::Options options;
    options.join_code = "ABCDEF";
    options.video_overrides = {.monitor = true, .pipeline = true, .reflex = true};
    options.window.monitor.reset(); // --monitor secondary
    options.window.borderless = false;
    options.threaded = true;
    options.cap_fps = 0;
    options.reflex = av::ReflexMode::off;
    options.vsync = true;
    options.apply_saved_video(saved, 2);
    CHECK_FALSE(options.window.monitor.has_value());
    CHECK_FALSE(options.window.borderless);
    CHECK(options.threaded);
    CHECK(options.cap_fps == 0u);
    CHECK(options.reflex == av::ReflexMode::off);
    CHECK(options.vsync);
}

TEST_CASE("Live video edits work in both directions and preserve unrelated launch overrides")
{
    aimval::Options options;
    auto& saved = options.player.emplace();
    saved.borderless = saved.threaded = true;
    saved.monitor = 1;
    saved.cap = 144;
    saved.reflex = 0;
    saved.vsync = false;
    options.cap_fps = 240;
    options.apply_saved_video(saved, 2);
    auto next = saved;
    next.vsync = true;
    options.apply_video_edits(next, 2);
    CHECK(options.vsync);
    CHECK(options.cap_fps == 240u);
    next.borderless = next.threaded = false;
    next.monitor = 2;
    next.cap = 0;
    next.reflex = 2;
    options.apply_video_edits(next, 2);
    CHECK_FALSE(options.window.borderless);
    CHECK_FALSE(options.threaded);
    CHECK(options.window.monitor == 2u);
    CHECK(options.cap_fps == 0u);
    CHECK(options.reflex == av::ReflexMode::boost);
    next.vsync = false;
    next.borderless = next.threaded = true;
    next.monitor = 3;
    next.cap = 144;
    next.reflex = 0;
    options.apply_video_edits(next, 2);
    CHECK_FALSE(options.vsync);
    CHECK(options.window.borderless);
    CHECK(options.threaded);
    CHECK(options.window.monitor == 1u);
    CHECK(options.cap_fps == 144u);
    CHECK(options.reflex == av::ReflexMode::off);
}

TEST_CASE("Capture monitor defaults do not override explicit selection")
{
    aimval::Options options;
    options.select_capture_monitor();
    CHECK_FALSE(options.window.monitor.has_value());
    options.window.hidden = true;
    options.select_capture_monitor();
    CHECK(options.window.monitor == 1u);
    options.video_overrides.monitor = true;
    options.window.monitor = 3;
    options.select_capture_monitor();
    CHECK(options.window.monitor == 3u);
    options.window.hidden = false;
    options.select_capture_monitor();
    CHECK(options.window.monitor == 3u);
}

TEST_CASE("Frame trace rejects missing or reordered steps and unintended threads")
{
    av::FrameTrace trace;
    for (unsigned i = 0; i < av::FrameTrace::step_count; ++i) {
        const auto step = static_cast<av::FrameStep>(i);
        if (step != av::FrameStep::trigger_flash) {
            trace.record(step);
        }
    }
    CHECK(trace.valid(false));
    CHECK_FALSE(trace.valid(true));
    std::swap(trace.entries[1], trace.entries[2]);
    CHECK_FALSE(trace.valid(false));
}

TEST_CASE("Missing Reflex device leaves the waitable timer in control")
{
    av::Latency latency(nullptr);
    latency.configure(av::ReflexMode::boost, 500, 500);
    const auto before = av::monotonic_ns();
    latency.sleep();
    latency.sleep();
    CHECK(av::monotonic_ns() - before >= 2'000'000);
    CHECK_FALSE(latency.available());
    CHECK(latency.effective_mode() == av::ReflexMode::off);
    CHECK(latency.driver_interval_us() == 0);
    CHECK(latency.stats().frames == 0);

    latency.configure(av::ReflexMode::boost, 30, 0, false);
    latency.sleep();
    const auto background = av::monotonic_ns();
    latency.sleep();
    CHECK(av::monotonic_ns() - background >= 33'000'000);
    CHECK(latency.effective_mode() == av::ReflexMode::off);
}

TEST_CASE("Drill idle measurement opt-in preserves existing play-test flags and rejects conflicting modes")
{
    CHECK_FALSE(aimval::Options::env_flag_true(nullptr));
    CHECK_FALSE(aimval::Options::env_flag_true(""));
    CHECK_FALSE(aimval::Options::env_flag_true("0"));
    CHECK_FALSE(aimval::Options::env_flag_true("false"));
    CHECK_FALSE(aimval::Options::env_flag_true("FALSE"));
    CHECK(aimval::Options::env_flag_true("1"));
    CHECK(aimval::Options::env_flag_true("true"));

    aimval::Options options;
    CHECK_FALSE(options.drill_idle_measurement(true));

    options.play_test = "ascent-a-main-attack-pre-aim-easy.json";
    CHECK_FALSE(options.drill_idle_measurement(false));
    CHECK(options.drill_idle_measurement(true));

    {
        auto conflict = options;
        conflict.smoke = true;
        CHECK_FALSE(conflict.drill_idle_measurement(true));
    }
    {
        auto conflict = options;
        conflict.perf_idle = true;
        CHECK_FALSE(conflict.drill_idle_measurement(true));
    }
    {
        auto conflict = options;
        conflict.switch_test = true;
        CHECK_FALSE(conflict.drill_idle_measurement(true));
    }
    {
        auto conflict = options;
        conflict.auto_walk.emplace();
        CHECK_FALSE(conflict.drill_idle_measurement(true));
    }
    {
        auto conflict = options;
        conflict.play_test_fixed_step = true;
        CHECK_FALSE(conflict.drill_idle_measurement(true));
    }
}

TEST_CASE("Drill idle exit report rejects completed, dead, untimed, or zero-elapsed drills")
{
    const nlohmann::json valid{
        {"frames", 120u},
        {"marker_order_ok", true},
        {"map_batches", {{"drawn", 42u}}},
        {"drill", {{"duration", 60.0}, {"time", 35.2}, {"complete", false}, {"player_died", false}}},
    };
    CHECK(aimval::Options::valid_drill_idle_report(valid));

    {
        auto completed = valid;
        completed["drill"]["complete"] = true;
        CHECK_FALSE(aimval::Options::valid_drill_idle_report(completed));
    }
    {
        auto expired = valid;
        expired["drill"]["time"] = 60.0;
        CHECK_FALSE(aimval::Options::valid_drill_idle_report(expired));
    }
    {
        auto dead = valid;
        dead["drill"]["player_died"] = true;
        CHECK_FALSE(aimval::Options::valid_drill_idle_report(dead));
    }
    {
        auto untimed = valid;
        untimed["drill"]["duration"] = 0.0;
        CHECK_FALSE(aimval::Options::valid_drill_idle_report(untimed));
    }
    {
        auto zero_time = valid;
        zero_time["drill"]["time"] = 0.0;
        CHECK_FALSE(aimval::Options::valid_drill_idle_report(zero_time));
    }
    {
        auto zero_frames = valid;
        zero_frames["frames"] = 0u;
        CHECK_FALSE(aimval::Options::valid_drill_idle_report(zero_frames));
    }
    {
        auto zero_batches = valid;
        zero_batches["map_batches"]["drawn"] = 0u;
        CHECK_FALSE(aimval::Options::valid_drill_idle_report(zero_batches));
    }
}
