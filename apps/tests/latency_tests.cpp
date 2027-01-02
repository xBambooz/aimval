#include "av/core/clock.hpp"
#include "av/latency/latency.hpp"
#include "../client/client.hpp"
#include "../client/frame_report.hpp"
#include "../client/render_mailbox.hpp"

#include <doctest/doctest.h>
#include <limits>

TEST_CASE("Borderless DXGI presentation drops queued frames after focus loss")
{
    for (const bool supported : {false, true}) {
        for (const bool foreground : {true, false, true}) {
            const UINT nonblocking = foreground ? 0U : DXGI_PRESENT_DO_NOT_WAIT;
            const auto synced = av::present_parameters(true, supported, false, foreground);
            CHECK(synced.sync_interval == 1);
            CHECK(synced.flags == nonblocking);
            const auto unsynced = av::present_parameters(false, supported, false, foreground);
            CHECK(unsynced.sync_interval == 0);
            const UINT tearing = supported ? DXGI_PRESENT_ALLOW_TEARING : 0U;
            CHECK(unsynced.flags == (nonblocking | tearing));
            CHECK(av::present_parameters(false, supported, true, foreground).flags == nonblocking);
            CHECK(av::present_parameters(true, supported, true, foreground).flags == nonblocking);
        }
    }
}

#ifdef _WIN32
TEST_CASE("Borderless focus changes reuse the D3D11 back buffer")
{
    USEROBJECTFLAGS flags{};
    if (!GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &flags, sizeof(flags), nullptr)
        || !(flags.dwFlags & WSF_VISIBLE)) {
        MESSAGE("Swap chain test requires an interactive window station");
        return;
    }
    av::Window window({.monitor = 1, .borderless = true, .no_activate = true, .hidden = true});
    av::D3D11Renderer renderer(window.handle(), false);
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target(renderer.target());
    REQUIRE(target.Get() != nullptr);

    for (const bool active : {false, true, false, true}) {
        SendMessageW(window.handle(), WM_ACTIVATEAPP, active, 0);
        SendMessageW(window.handle(), WM_ACTIVATE, active ? WA_ACTIVE : WA_INACTIVE, 0);
        REQUIRE(window.pump_messages());
        REQUIRE(renderer.resize());
        CHECK(renderer.target() == target.Get());
    }
    target.Reset();
    renderer.set_fullscreen(true, false);
    REQUIRE(renderer.resize());
    CHECK_FALSE(renderer.exclusive());
    target = renderer.target();
    renderer.set_fullscreen(true, false);
    CHECK(renderer.target() == target.Get());
    target.Reset();
    renderer.set_fullscreen(false, false);
    CHECK(renderer.resize());
    CHECK_FALSE(renderer.exclusive());
}
#endif

TEST_CASE("Fullscreen keeps its saved selection separate from borderless and explicit windowed launches")
{
    aimval::Options options;
    aimval::PlayerSettings saved;
    saved.fullscreen = saved.borderless = true;
    options.player = saved;
    options.apply_saved_video(saved, 1);
    CHECK(options.window.fullscreen);
    saved.fullscreen = false;
    options.apply_video_edits(saved, 1);
    CHECK_FALSE(options.window.fullscreen);
    CHECK(options.window.borderless);
    options.window.borderless = false;
    saved.fullscreen = true;
    options.apply_saved_video(saved, 1);
    CHECK_FALSE(options.window.fullscreen);
    CHECK_FALSE(options.window.borderless);
}

TEST_CASE("Menus honor caps and reserve idle pacing for nonblocking presentation")
{
    for (const bool vsync : {false, true}) {
        CHECK_FALSE(aimval::menu_needs_idle_wait(144, vsync, true));
        CHECK_FALSE(aimval::menu_needs_idle_wait(30, vsync, false));
        CHECK_FALSE(aimval::menu_needs_idle_wait(20, vsync, false));
        CHECK(aimval::menu_needs_idle_wait(0, vsync, false));
    }
    CHECK(aimval::menu_needs_idle_wait(0, false, true));
    CHECK_FALSE(aimval::menu_needs_idle_wait(0, true, true));
}

TEST_CASE("Launch video defaults honor a saved cap and a missing monitor")
{
    aimval::PlayerSettings saved;
    saved.monitor = 3;
    saved.borderless = false;
    saved.frame_warp = true;
    saved.cap = 0;
    saved.reflex = 2;
    saved.vsync = true;
    aimval::Options options;
    options.frame_warp_built = true;
    options.apply_saved_video(saved, 2);
    CHECK(options.window.monitor == 1u);
    CHECK_FALSE(options.window.borderless);
    CHECK_FALSE(options.threaded);
    CHECK(options.cap_fps == 0u);
    CHECK(options.reflex == av::ReflexMode::boost);
    CHECK(options.vsync);

    saved.cap = 480;
    aimval::Options custom;
    custom.frame_warp_built = false;
    custom.apply_saved_video(saved, 3);
    CHECK(custom.window.monitor == 3u);
    CHECK(custom.cap_fps == 480u);
    CHECK(custom.threaded);
}

TEST_CASE("Explicit session options beat saved video defaults, including unlimited FPS")
{
    aimval::PlayerSettings saved;
    saved.monitor = 1;
    saved.borderless = true;
    saved.frame_warp = true;
    saved.cap = 144;
    saved.reflex = 2;
    saved.vsync = false;
    aimval::Options options;
    options.frame_warp_built = true;
    options.join_code = "ABCDEF";
    options.video_overrides = {.monitor = true, .pipeline = true, .reflex = true, .fps_cap = true};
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
    options.player = saved;
    auto next = saved;
    next.cap = 327;
    options.apply_video_edits(next, 2);
    CHECK(options.cap_fps == 0u);
    CHECK(options.player->cap == 327);
}

TEST_CASE("Live video edits work in both directions and preserve unrelated launch overrides")
{
    aimval::Options options;
    options.frame_warp_built = true;
    auto& saved = options.player.emplace();
    saved.borderless = true;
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
    next.borderless = false;
    next.frame_warp = true;
    next.monitor = 2;
    next.cap = 0;
    next.reflex = 2;
    options.apply_video_edits(next, 2);
    CHECK_FALSE(options.window.borderless);
    CHECK_FALSE(options.threaded);
    CHECK(options.window.monitor == 2u);
    CHECK(options.cap_fps == 0u);
    CHECK(options.reflex == av::ReflexMode::boost);
    next.anti_aliasing = 3; // MSAA 4x turns Frame Warp off.
    options.apply_video_edits(next, 2);
    CHECK(options.threaded);
    next.anti_aliasing = 1;
    options.apply_video_edits(next, 2);
    CHECK_FALSE(options.threaded);
    next.vsync = false;
    next.borderless = true;
    next.frame_warp = false;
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

TEST_CASE("Baseline spike ranking keeps the 20 longest intervals and orders ties by ID")
{
    using Record = aimval::Results::BaselineRecord;
    std::array<Record, 24> rows;
    std::vector<const Record*> ranked;
    aimval::rank_baseline_spikes(ranked);
    CHECK(ranked.empty());

    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i].id = rows.size() - i;
        rows[i].interval_ms = i < 4 ? 5.0 : 2.0;
        ranked.push_back(&rows[i]);
    }
    aimval::rank_baseline_spikes(ranked);
    REQUIRE(ranked.size() == 20);
    for (std::size_t i = 0; i < ranked.size(); ++i) {
        CHECK(ranked[i]->id == (i < 4 ? 21 + i : i - 3));
    }

    ranked = {&rows[10], &rows[2]};
    aimval::rank_baseline_spikes(ranked);
    REQUIRE(ranked.size() == 2);
    CHECK(ranked[0]->id == 22);
    CHECK(ranked[1]->id == 14);
}

TEST_CASE("Baseline spike eligibility preserves capture attribution and capacity")
{
    for (const bool threaded : {false, true}) {
        CAPTURE(threaded);
        aimval::Results results(1, true);
        av::FrameTrace trace;
        trace.size = av::FrameTrace::step_count;
        for (unsigned i = 0; i < trace.size; ++i) {
            const auto step = static_cast<av::FrameStep>(i);
            const unsigned thread = threaded && step >= av::FrameStep::render_submit_start ? 2 : 1;
            trace.entries[i] = {step, thread, i + 1};
        }
        results.last_frame_ms = 5.0;
        results.capture_baseline(1, trace, {}, threaded, true);
        results.capture_baseline(2, trace, {}, threaded, true);
        results.capture_baseline(3, trace, {}, threaded, false);
        results.capture_baseline(4, trace, {}, threaded, true);
        results.capture_baseline(5, {}, {}, threaded, true);
        results.last_frame_ms = std::numeric_limits<double>::infinity();
        results.capture_baseline(6, trace, {}, threaded, true);
        results.last_frame_ms = 5.0;
        results.capture_baseline(8, trace, {}, threaded, true);

        const auto reason = [&](std::size_t i) {
            return aimval::baseline_invalid_reason(results.baseline[i]);
        };
        REQUIRE(results.baseline.size() == 7);
        CHECK(reason(0) == doctest::String("missing_previous_present"));
        CHECK(reason(1) == nullptr);
        CHECK(results.baseline[1].interval_ms.value() == 5.0);
        CHECK(reason(2) == doctest::String("not_presented"));
        CHECK(reason(3) == doctest::String("missing_previous_present"));
        CHECK(reason(4) == doctest::String("marker_order"));
        CHECK(reason(5) == doctest::String("invalid_interval"));
        CHECK(reason(6) == doctest::String("missing_previous_present"));

        const auto capacity = aimval::Results::baseline_capacity;
        for (std::size_t i = results.baseline.size(); i < capacity + 2; ++i) {
            results.capture_baseline(i + 2, trace, {}, threaded, true);
        }
        REQUIRE(results.baseline.size() == capacity);
        CHECK(results.baseline.front().id == 1);
        CHECK(results.baseline.back().id == capacity + 1);
        CHECK(results.baseline_dropped == 2);
    }
}

TEST_CASE("AMD Anti-Lag 2 uses the active Radeon adapter and maps boost to binary On")
{
    static_assert(av::use_amd_anti_lag_adapter(0x1002));
    static_assert(!av::use_amd_anti_lag_adapter(0x10de));
    static_assert(!av::use_amd_anti_lag_adapter(0x8086));
    static_assert(!av::use_amd_anti_lag_adapter(0));
    static_assert(!av::amd_anti_lag_requested(av::ReflexMode::off, true));
    static_assert(av::amd_anti_lag_requested(av::ReflexMode::on, true));
    static_assert(av::amd_anti_lag_requested(av::ReflexMode::boost, true));
    static_assert(!av::amd_anti_lag_requested(av::ReflexMode::on, false));
    static_assert(!av::amd_anti_lag_requested(av::ReflexMode::boost, false));

    av::Latency latency(nullptr);
    latency.configure(av::ReflexMode::boost, 0, 0);
    latency.before_input();
    CHECK_FALSE(latency.amd_device());
    CHECK_FALSE(latency.amd_available());
    CHECK_FALSE(latency.amd_effective());
    CHECK(latency.amd_updates() == 0);
    CHECK(latency.amd_update_errors() == 0);
    latency.shutdown_amd();
    latency.shutdown_amd();
    CHECK_FALSE(latency.amd_available());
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
    CHECK(latency.pacing_stats().cap_fps == 500);
    CHECK(latency.pacing_stats().frames == 2);
    CHECK(latency.pacing_stats().intervals == 1);
    CHECK(latency.pacing_stats().driver_calls == 0);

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

TEST_CASE("Frame deadline removes cumulative sleep overshoot at high cap rates")
{
    for (unsigned fps : {240u, 480u}) {
        av::FrameDeadline clock;
        clock.reset(fps);
        std::uint64_t now = 5'000'000;
        clock.complete(now);
        const auto first = now;
        // Simulate a Windows timer that wakes 400 us late every frame.
        for (unsigned i = 0; i < fps * 4; ++i) {
            const auto due = clock.target(now);
            CHECK(due > now);
            CHECK(due - now >= clock.period() * 3 / 4);
            now = due + 400'000;
            clock.complete(now);
        }
        const auto elapsed = now - first;
        CHECK(elapsed >= 4'000'000'000ULL);
        CHECK(elapsed < 4'001'000'000ULL);
    }
}

TEST_CASE("Frame deadline rebases missed cadence and does not add after driver satisfied target")
{
    av::FrameDeadline clock;
    clock.reset(480);
    std::uint64_t now = 100'000'000;
    CHECK(clock.target(now) == now);
    clock.complete(now);
    const auto due = clock.target(now);
    now = due + 10'000; // vendor waited sufficiently; application must not wait
    CHECK(clock.target(now) <= now);
    clock.complete(now);
    now += 100'000'000; // missed several frames
    CHECK(clock.target(now) < now);
    clock.complete(now);
    CHECK(clock.target(now) - now == clock.period());
    clock.reset(0);
    CHECK(clock.target(now) == now);
    clock.complete(now);
    CHECK(clock.target(now + 1) == now + 1);
    clock.reset(240);
    CHECK(clock.target(now) == now);
}

TEST_CASE("Frame pacing driver intervals are independent of low latency mode")
{
    static_assert(av::vendor_interval_us(0) == 0);
    static_assert(av::vendor_interval_us(240) == 4167);
    static_assert(av::vendor_interval_us(480) == 2084);
    static_assert(av::pacing_spin_ns(false, 500, 500'000, 2'083'334) == 0);
    static_assert(av::pacing_spin_ns(true, 0, 250'000, 2'083'334) == 250'000);
    static_assert(av::pacing_spin_ns(true, 10000, 750'000, 2'083'334) <= 750'000);
    static_assert(av::pacing_learn_ns(250'000, 400'000) == 525'000);
    static_assert(av::pacing_learn_ns(525'000, 0) < 525'000);
}

TEST_CASE("Render mailbox reuses bounded slots and preserves FIFO across overflow")
{
    struct Frame {
        unsigned id{};
        std::unique_ptr<unsigned> owned;
    };
    aimval::RenderMailbox<Frame> queue(1);
    for (unsigned i = 0; i < 1000; ++i) {
        queue.push_back(Frame{i, std::make_unique<unsigned>(i)});
        REQUIRE(queue.size() == 1);
        CHECK(queue.front().id == i);
        CHECK(*queue.back().owned == i);
        queue.pop_front();
    }
    CHECK(queue.empty());
    CHECK(queue.ring_pushes() == 1000);
    CHECK(queue.overflow_pushes() == 0);

    for (unsigned i = 0; i < 8; ++i)
        queue.push_back(Frame{i, std::make_unique<unsigned>(i)});
    queue.pop_front();
    queue.pop_front();
    queue.push_back(Frame{8, std::make_unique<unsigned>(8)});
    CHECK(queue.back().id == 8);
    for (unsigned expected = 2; expected <= 8; ++expected) {
        REQUIRE(!queue.empty());
        CHECK(queue.front().id == expected);
        CHECK(*queue.front().owned == expected);
        queue.pop_front();
    }
    CHECK(queue.empty());
    CHECK(queue.overflow_pushes() == 6);
    queue.push_back(Frame{9, std::make_unique<unsigned>(9)});
    CHECK(queue.ring_pushes() == 1004);
}
