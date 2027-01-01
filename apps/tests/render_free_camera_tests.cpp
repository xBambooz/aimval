#include "../client/map_session.hpp"
#include "../client/frame_profile.hpp"

#include "av/core/json.hpp"
#include "av/input/raw_input.hpp"
#include "av/render/map_profiler.hpp"
#include "engine/render/src/map_target_cache.hpp"

#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <thread>

namespace {

namespace fs = std::filesystem;

constexpr unsigned key_w = 87;
constexpr unsigned key_space = 32;
constexpr unsigned key_shift = 160;

aimval::FreeCamera make_camera(const av::MapCamera& start)
{
    const fs::path data = fs::path(AV_TEST_SOURCE_ROOT) / "data";
    return aimval::FreeCamera(data, av::read_json(data / "input" / "default-binds.json"), start);
}

av::InputSample keys(std::initializer_list<unsigned> pressed)
{
    av::InputSample sample;
    for (const auto key : pressed) {
        sample.edges.push_back({key, true, 0});
    }
    return sample;
}

float distance(const std::array<float, 3>& a, const std::array<float, 3>& b)
{
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) +
                     (a[2] - b[2]) * (a[2] - b[2]));
}

// The first step starts the clock, so each case steps once, waits and steps again.
void settle(aimval::FreeCamera& camera, double yaw, double pitch)
{
    camera.step({}, yaw, pitch);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

}

TEST_CASE("free camera flies along the view direction from the tuned speed")
{
    av::MapCamera start;
    start.eye = {10, 2, -5};
    auto camera = make_camera(start);
    settle(camera, 90, 0);
    camera.step(keys({key_w}), 90, 0);
    const auto& moved = camera.camera();
    // Yaw 90 degrees faces negative x. Speed 6 m/s for 50 to 100 ms (the step clamps at 100 ms).
    CHECK(moved.eye[0] < 10 - 0.2f);
    CHECK(moved.eye[0] > 10 - 0.7f);
    CHECK(std::abs(moved.eye[1] - 2) < 1e-4f);
    CHECK(std::abs(moved.eye[2] + 5) < 1e-3f);
    CHECK(moved.yaw == doctest::Approx(1.5707964f));
}

TEST_CASE("free camera follows pitch and moves straight up on jump")
{
    av::MapCamera start;
    start.eye = {0, 0, 0};
    auto camera = make_camera(start);
    settle(camera, 0, 45);
    camera.step(keys({key_w}), 0, 45);
    CHECK(camera.camera().eye[1] > 0.1f);
    CHECK(camera.camera().eye[2] < -0.1f);

    auto lifted = make_camera(start);
    settle(lifted, 0, 0);
    lifted.step(keys({key_space}), 0, 0);
    CHECK(lifted.camera().eye[1] > 0.2f);
    CHECK(std::abs(lifted.camera().eye[0]) < 1e-4f);
    CHECK(std::abs(lifted.camera().eye[2]) < 1e-4f);
}

TEST_CASE("free camera shift is faster than walking speed")
{
    av::MapCamera start;
    auto slow = make_camera(start);
    auto fast = make_camera(start);
    // Each camera waits the same time before its own step, so the ratio follows the tuning.
    settle(slow, 0, 0);
    slow.step(keys({key_w}), 0, 0);
    settle(fast, 0, 0);
    fast.step(keys({key_w, key_shift}), 0, 0);
    CHECK(distance(fast.camera().eye, start.eye) > distance(slow.camera().eye, start.eye) * 2);
}

TEST_CASE("default map pass registry validates and preserves execution order")
{
    const auto& registry = av::default_map_pass_registry();
    CHECK(registry.passes().size() == av::map_pass_count);

    const auto validation = registry.validate(true);
    INFO([&] {
        std::string joined;
        for (const auto& err : validation.errors) {
            joined += err + "\n";
        }
        return joined;
    }());
    CHECK(validation.valid);

    for (unsigned i = 0; i < av::map_pass_count; ++i) {
        const auto pass = static_cast<av::MapPass>(i);
        const auto* desc = registry.find(pass);
        REQUIRE(desc != nullptr);
        CHECK(desc->name == av::map_pass_name(pass));
    }

    const auto ordered = registry.ordered_passes();
    REQUIRE(ordered.size() == av::map_pass_count);
    const std::array<av::MapPass, av::map_pass_count> expected_order{
        av::MapPass::full_shadow,
        av::MapPass::cascade0,
        av::MapPass::cascade1,
        av::MapPass::cascade2,
        av::MapPass::map_draw,
        av::MapPass::map_sky,
        av::MapPass::map_prepass,
        av::MapPass::map_lit,
        av::MapPass::map_blend,
        av::MapPass::map_post,
        av::MapPass::map_post_opaque,
        av::MapPass::map_post_vfx,
        av::MapPass::map_post_cues,
        av::MapPass::map_post_resolve,
        av::MapPass::viewmodel,
        av::MapPass::finish,
        av::MapPass::ui,
    };
    for (std::size_t i = 0; i < expected_order.size(); ++i) {
        CHECK(ordered[i]->pass == expected_order[i]);
    }

    CHECK_FALSE(registry.find(av::MapPass::map_draw)->optional);
    CHECK(registry.find(av::MapPass::full_shadow)->optional);
    CHECK(registry.find(av::MapPass::cascade0)->optional);
    CHECK_FALSE(registry.find(av::MapPass::finish)->optional);
    CHECK_FALSE(registry.find(av::MapPass::ui)->optional);
}

TEST_CASE("map pass registry detects cycles, ordering errors, duplicates and unproduced reads")
{
    av::MapPassRegistry missing;
    missing.add_pass({av::MapPass::map_draw, "map_draw", av::PassScope::map, false, false, {}, 0});
    CHECK_FALSE(missing.validate(true).valid);
    CHECK(missing.validate(false).valid);

    av::MapPassRegistry duplicate;
    duplicate.add_pass({av::MapPass::map_draw, "map_draw", av::PassScope::map, false, false, {}, 0});
    duplicate.add_pass({av::MapPass::map_draw, "map_draw", av::PassScope::map, false, false, {}, 1});
    CHECK_FALSE(duplicate.validate(false).valid);

    av::MapPassRegistry cycle;
    cycle.add_pass({av::MapPass::cascade0, "cascade0", av::PassScope::map, true, false, {}, 0,
                    {}, {{av::MapPass::cascade1, true}}});
    cycle.add_pass({av::MapPass::cascade1, "cascade1", av::PassScope::map, true, false, {}, 1,
                    {}, {{av::MapPass::cascade0, true}}});
    CHECK_FALSE(cycle.validate(false).valid);

    av::MapPassRegistry bad_resource;
    bad_resource.add_pass({av::MapPass::map_draw, "map_draw", av::PassScope::map, false, false, {}, 0,
                           {{av::PassResource::shadow_map, av::PassAccess::read},
                            {av::PassResource::scene_color, av::PassAccess::write}},
                           {}});
    CHECK_FALSE(bad_resource.validate(false).valid);
}

TEST_CASE("map pass registry validates runtime pass samples")
{
    const auto& registry = av::default_map_pass_registry();

    av::MapPassSample minimal{};
    minimal.pass_ms.fill(-1.0f);
    minimal.pass_ms[static_cast<unsigned>(av::MapPass::map_draw)] = 1.2f;
    CHECK(registry.validate_sample(minimal, false, false).valid);
    CHECK_FALSE(registry.validate_sample(minimal, true, false).valid);
    CHECK_FALSE(registry.validate_sample(minimal, false, true).valid);

    av::MapPassSample detail_and_client = minimal;
    detail_and_client.pass_ms[static_cast<unsigned>(av::MapPass::map_lit)] = 0.7f;
    detail_and_client.pass_ms[static_cast<unsigned>(av::MapPass::map_blend)] = 0.2f;
    detail_and_client.pass_ms[static_cast<unsigned>(av::MapPass::finish)] = 0.3f;
    detail_and_client.pass_ms[static_cast<unsigned>(av::MapPass::ui)] = 0.4f;
    CHECK(registry.validate_sample(detail_and_client, true, true).valid);

    auto orphan_blend = detail_and_client;
    orphan_blend.pass_ms[static_cast<unsigned>(av::MapPass::map_lit)] = -1.0f;
    CHECK_FALSE(registry.validate_sample(orphan_blend, true, true).valid);

    av::MapPassSample detail_while_disabled = minimal;
    detail_while_disabled.pass_ms[static_cast<unsigned>(av::MapPass::map_sky)] = 0.1f;
    CHECK_FALSE(registry.validate_sample(detail_while_disabled, false, false).valid);

    av::MapPassSample orphan_child{};
    orphan_child.pass_ms.fill(-1.0f);
    orphan_child.pass_ms[static_cast<unsigned>(av::MapPass::map_lit)] = 0.7f;
    orphan_child.pass_ms[static_cast<unsigned>(av::MapPass::map_blend)] = 0.2f;
    CHECK_FALSE(registry.validate_sample(orphan_child, true, false).valid);

    av::MapPassSample non_finite = minimal;
    non_finite.pass_ms[static_cast<unsigned>(av::MapPass::cascade0)] =
        std::numeric_limits<float>::quiet_NaN();
    CHECK_FALSE(registry.validate_sample(non_finite, false, false).valid);

    av::MapPassSample negative_span = minimal;
    negative_span.span_ms = -0.5f;
    CHECK_FALSE(registry.validate_sample(negative_span, false, false).valid);

    av::MapPassSample nan_span = minimal;
    nan_span.span_ms = std::numeric_limits<float>::quiet_NaN();
    CHECK_FALSE(registry.validate_sample(nan_span, false, false).valid);

    av::MapPassSample inf_span = minimal;
    inf_span.span_ms = std::numeric_limits<float>::infinity();
    CHECK_FALSE(registry.validate_sample(inf_span, false, false).valid);

    av::MapPassSample neg_inf_span = minimal;
    neg_inf_span.span_ms = -std::numeric_limits<float>::infinity();
    CHECK_FALSE(registry.validate_sample(neg_inf_span, false, false).valid);

    av::MapPassRegistry dup_order;
    dup_order.add_pass({av::MapPass::cascade0, "cascade0", av::PassScope::map, true, false, {}, 0});
    dup_order.add_pass({av::MapPass::map_draw, "map_draw", av::PassScope::map, false, false, {}, 0});
    CHECK_FALSE(dup_order.validate(false).valid);
}

TEST_CASE("frame profile summarizes deterministic frame times and rejects invalid inputs")
{
    std::vector<double> samples;
    samples.reserve(100);
    for (int i = 1; i <= 100; ++i) {
        samples.push_back(static_cast<double>(i));
    }
    const auto summary = av::summarize_frame_times(samples);
    REQUIRE(summary.valid);
    CHECK(summary.samples == 100);
    CHECK(summary.p50_ms == doctest::Approx(50.5));
    CHECK(summary.p95_ms == doctest::Approx(95.0));
    CHECK(summary.p99_ms == doctest::Approx(99.0));
    CHECK(summary.worst_ms == doctest::Approx(100.0));
    CHECK(summary.mean_ms == doctest::Approx(50.5));
    CHECK(summary.native_fps == doctest::Approx(1000.0 / 50.5));
    CHECK(summary.one_percent_low_fps == doctest::Approx(10.0));

    const std::array<double, 1> single_sample{4.0};
    const auto single = av::summarize_frame_times(single_sample);
    REQUIRE(single.valid);
    CHECK(single.samples == 1);
    CHECK(single.p50_ms == doctest::Approx(4.0));
    CHECK(single.p95_ms == doctest::Approx(4.0));
    CHECK(single.p99_ms == doctest::Approx(4.0));
    CHECK(single.worst_ms == doctest::Approx(4.0));
    CHECK(single.mean_ms == doctest::Approx(4.0));
    CHECK(single.native_fps == doctest::Approx(250.0));
    CHECK(single.one_percent_low_fps == doctest::Approx(250.0));

    const std::array<double, 5> odd_unsorted{5.0, 1.0, 3.0, 2.0, 4.0};
    const auto odd = av::summarize_frame_times(odd_unsorted);
    REQUIRE(odd.valid);
    CHECK(odd.p50_ms == doctest::Approx(3.0));

    std::vector<double> tail_samples;
    tail_samples.reserve(240);
    for (int i = 240; i >= 1; --i) {
        tail_samples.push_back(static_cast<double>(i));
    }
    const auto tail = av::summarize_frame_times(tail_samples);
    REQUIRE(tail.valid);
    CHECK(tail.samples == 240);
    CHECK(tail.p50_ms == doctest::Approx(120.5));
    CHECK(tail.p95_ms == doctest::Approx(228.0));
    CHECK(tail.p99_ms == doctest::Approx(238.0));
    CHECK(tail.worst_ms == doctest::Approx(240.0));
    // slow_count = ceil(0.01 * 240) = 3 -> mean of {238, 239, 240} = 239.0.
    CHECK(tail.one_percent_low_fps == doctest::Approx(1000.0 / 239.0));

    CHECK_FALSE(av::summarize_frame_times({}).valid);

    const std::array<double, 3> with_zero{1.0, 0.0, 2.0};
    CHECK_FALSE(av::summarize_frame_times(with_zero).valid);

    const std::array<double, 3> with_negative{1.0, -1.0, 2.0};
    CHECK_FALSE(av::summarize_frame_times(with_negative).valid);

    const std::array<double, 3> with_nan{
        1.0, std::numeric_limits<double>::quiet_NaN(), 2.0};
    CHECK_FALSE(av::summarize_frame_times(with_nan).valid);

    const std::array<double, 3> with_inf{
        1.0, std::numeric_limits<double>::infinity(), 2.0};
    CHECK_FALSE(av::summarize_frame_times(with_inf).valid);

    const std::array<double, 3> with_neg_inf{
        1.0, -std::numeric_limits<double>::infinity(), 2.0};
    CHECK_FALSE(av::summarize_frame_times(with_neg_inf).valid);

    std::vector<double> gpu_tail_samples;
    gpu_tail_samples.reserve(240);
    for (int i = 1; i <= 240; ++i) {
        gpu_tail_samples.push_back(0.5 * static_cast<double>(i));
    }
    const auto run = av::summarize_benchmark_run(240, 250.0, tail_samples, gpu_tail_samples);
    CHECK(run.fps == doctest::Approx(960.0));
    CHECK(run.cpu.p50_ms == doctest::Approx(120.5));
    CHECK(run.cpu.one_percent_low_fps == doctest::Approx(1000.0 / 239.0));
    CHECK(run.gpu.p50_ms == doctest::Approx(60.25));
    CHECK(run.gpu.one_percent_low_fps == doctest::Approx(1000.0 / 119.5));

    CHECK_THROWS_AS((void)av::summarize_benchmark_run(0, 250.0, tail_samples, gpu_tail_samples),
                    std::runtime_error);
    CHECK_THROWS_AS((void)av::summarize_benchmark_run(240, 0.0, tail_samples, gpu_tail_samples),
                    std::runtime_error);
    CHECK_THROWS_AS((void)av::summarize_benchmark_run(240, -1.0, tail_samples, gpu_tail_samples),
                    std::runtime_error);
    CHECK_THROWS_AS(
        (void)av::summarize_benchmark_run(240, std::numeric_limits<double>::quiet_NaN(),
                                          tail_samples, gpu_tail_samples),
        std::runtime_error);
    CHECK_THROWS_AS(
        (void)av::summarize_benchmark_run(240, std::numeric_limits<double>::infinity(),
                                          tail_samples, gpu_tail_samples),
        std::runtime_error);
    CHECK_THROWS_AS((void)av::summarize_benchmark_run(240, 250.0, tail_samples, {}),
                    std::runtime_error);
    CHECK_THROWS_AS((void)av::summarize_benchmark_run(240, 250.0, {}, gpu_tail_samples),
                    std::runtime_error);
    CHECK_THROWS_AS((void)av::summarize_benchmark_run(240, 250.0, with_zero, gpu_tail_samples),
                    std::runtime_error);
    CHECK_THROWS_AS(
        (void)av::summarize_benchmark_run(240, 250.0, tail_samples, with_negative),
        std::runtime_error);
    CHECK_THROWS_AS((void)av::summarize_benchmark_run(240, 250.0, tail_samples, with_nan),
                    std::runtime_error);
    CHECK_THROWS_AS((void)av::summarize_benchmark_run(240, 250.0, tail_samples, with_neg_inf),
                    std::runtime_error);
}

TEST_CASE("map post child diagnostics require their aggregate and preserve old indices")
{
    static_assert(static_cast<unsigned>(av::MapPass::map_post) == 12);
    static_assert(static_cast<unsigned>(av::MapPass::map_post_opaque) == 13);
    av::MapPassSample sample;
    sample.pass_ms.fill(-1.f);
    sample.span_ms = 2.f;
    sample.pass_ms[static_cast<unsigned>(av::MapPass::map_draw)] = .8f;
    sample.pass_ms[static_cast<unsigned>(av::MapPass::map_lit)] = .6f;
    sample.pass_ms[static_cast<unsigned>(av::MapPass::map_blend)] = .1f;
    sample.pass_ms[static_cast<unsigned>(av::MapPass::map_post_opaque)] = .3f;
    const auto& registry = av::default_map_pass_registry();
    CHECK_FALSE(registry.validate_sample(sample, true).valid);
    sample.pass_ms[static_cast<unsigned>(av::MapPass::map_post)] = .4f;
    CHECK(registry.validate_sample(sample, true).valid);
}

TEST_CASE("map GPU profiler keeps parent timestamps when nested passes overflow")
{
    av::map_profiler_detail::PassStack stack;
    CHECK(stack.push(4));
    CHECK(stack.push(-1));
    CHECK(stack.push(12));
    CHECK(stack.push(13));
    CHECK_FALSE(stack.push(14));
    CHECK_FALSE(stack.push(15));
    CHECK(stack.pop() == -1);
    CHECK(stack.pop() == -1);
    CHECK(stack.pop() == 13);
    CHECK(stack.pop() == 12);
    CHECK(stack.pop() == -1);
    CHECK(stack.pop() == 4);
    CHECK_FALSE(stack.complete());
    stack.clear();
    CHECK(stack.push(4));
    CHECK(stack.push(-1));
    CHECK(stack.pop() == -1);
    CHECK(stack.pop() == 4);
    CHECK(stack.complete());
    CHECK(stack.pop() == -1);
    CHECK_FALSE(stack.complete());
}

TEST_CASE("map GPU profiler reset stops at the first never-ready query")
{
    struct Slot { bool pending; bool ready; };
    std::array slots{Slot{true, true}, Slot{false, false}, Slot{true, false}, Slot{true, true}};
    unsigned calls = 0;
    const auto collect = [&](Slot& slot) {
        ++calls;
        if (!slot.ready) return false;
        slot.pending = false;
        return true;
    };
    CHECK_FALSE(av::map_profiler_detail::drain_pending(slots, collect));
    CHECK(calls == 2);
    CHECK_FALSE(slots[0].pending);
    CHECK(slots[2].pending);
    CHECK(slots[3].pending);
    slots[2].ready = true;
    CHECK(av::map_profiler_detail::drain_pending(slots, collect));
    CHECK(calls == 4);
    CHECK_FALSE(slots[2].pending);
    CHECK_FALSE(slots[3].pending);
}

TEST_CASE("map target cache retries partial depth and color view allocations")
{
    using av::map_detail::MapTargetCacheState;
    using av::map_detail::map_target_cache_matches;
    MapTargetCacheState bare{32, 32, 1, true, true, true};
    CHECK(map_target_cache_matches(bare, 32, 32, 1, false, false));
    auto partial = bare;
    partial.dsv = false;
    CHECK_FALSE(map_target_cache_matches(partial, 32, 32, 1, false, false));
    partial = bare;
    partial.complete = false;
    CHECK_FALSE(map_target_cache_matches(partial, 32, 32, 1, false, false));
    CHECK_FALSE(map_target_cache_matches(bare, 64, 32, 1, false, false));

    MapTargetCacheState sampled{32, 32, 4, true, true, true, true, true};
    CHECK(map_target_cache_matches(sampled, 32, 32, 4, false, true));
    partial = sampled;
    partial.depth_view = false;
    CHECK_FALSE(map_target_cache_matches(partial, 32, 32, 4, false, true));
    partial = sampled;
    partial.read_only_dsv = false;
    CHECK_FALSE(map_target_cache_matches(partial, 32, 32, 4, false, true));

    auto msaa = sampled;
    msaa.color = msaa.rtv = msaa.resolved = msaa.color_view = true;
    CHECK(map_target_cache_matches(msaa, 32, 32, 4, true, true));
    partial = msaa;
    partial.resolved = false;
    CHECK_FALSE(map_target_cache_matches(partial, 32, 32, 4, true, true));
    partial = msaa;
    partial.color_view = false;
    CHECK_FALSE(map_target_cache_matches(partial, 32, 32, 4, true, true));
    partial = msaa;
    partial.complete = false;
    CHECK_FALSE(map_target_cache_matches(partial, 32, 32, 4, true, true));
    CHECK_FALSE(map_target_cache_matches(msaa, 32, 32, 4, false, true));

    auto scaled = bare;
    scaled.color = scaled.rtv = scaled.color_view = true;
    CHECK(map_target_cache_matches(scaled, 32, 32, 1, true, false));
    scaled.resolved = true;
    CHECK_FALSE(map_target_cache_matches(scaled, 32, 32, 1, true, false));
}
