#include "av/render/render_mt/telemetry.hpp"

#include <cstdlib>
#include <iostream>

using namespace av::render_mt;

#define REQUIRE(x) do { if (!(x)) { std::cerr << "failed at line " << __LINE__ << ": " #x "\n"; return EXIT_FAILURE; } } while (false)

int main() {
    REQUIRE(serialize(Config{}) == "legacy:0");
    for (auto mode : {Mode::legacy, Mode::cpu_parallel, Mode::deferred_experimental}) {
        for (StageMask mask = 0; mask <= all_stages; ++mask) {
            const Config c{mode, mask};
            const auto decoded = parse(serialize(c));
            REQUIRE(decoded.has_value() == valid(c));
            if (decoded) REQUIRE(*decoded == c);
        }
    }
    for (auto bad : {"", "legacy", "legacy:1", "cpu_parallel:16",
                     "cpu_parallel:01", "cpu_parallel:-1", "cpu_parallel:1 ",
                     "deferred_experimental:42949672960", "unknown:0"})
        REQUIRE(!parse(bad));
    const Config cpu{Mode::cpu_parallel, bit(Stage::visibility)};
    REQUIRE(resolve(cpu, true).effective == Config{});
    REQUIRE(resolve(cpu, false, all_stages).reason == Fallback::serial_pipeline);
    REQUIRE(resolve(cpu, true, cpu_stages).effective == cpu);
    REQUIRE(!enabled(Config{}, Stage::visibility));
    REQUIRE(enabled(cpu, Stage::visibility));
    REQUIRE(!enabled(cpu, Stage::deferred_recording));

    constexpr auto installed = bit(Stage::visibility) | bit(Stage::animation);
    const Config live{Mode::cpu_parallel, installed};
    REQUIRE(resolve_live(std::nullopt, true, installed).effective == live);
    REQUIRE(resolve_live(std::nullopt, false, installed).requested == live);
    REQUIRE(resolve_live(std::nullopt, false, installed).reason == Fallback::serial_pipeline);
    // Same request after changing the pipeline must activate the live stages again.
    REQUIRE(resolve_live(std::nullopt, true, installed).effective == live);
    REQUIRE(resolve_live(Config{}, true, installed).effective == Config{});
    REQUIRE(resolve_live(cpu, true, installed).effective == cpu);
    REQUIRE(resolve_live(Config{Mode::cpu_parallel, bit(Stage::packets)}, true, installed)
                .reason == Fallback::stage_unavailable);
    REQUIRE(resolve_live(Config{Mode::deferred_experimental, installed}, true, installed)
                .reason == Fallback::stage_unavailable);
    REQUIRE(resolve_live(std::nullopt, true, 0).effective == Config{});
    REQUIRE(fallback_name(Fallback::serial_pipeline) == "serial_pipeline");

    const FrameKey key{7, {1, 2, 3}};
    struct Settings { unsigned samples; };
    Settings original{4};
    PublishedInput<Settings> input =
        std::make_shared<const FrameInput<Settings>>(key, View{}, original);
    original.samples = 1;
    REQUIRE(input->settings().samples == 4);
    FrameCancellation lifetime(key);
    auto token = lifetime.token();
    REQUIRE(can_publish(lifetime, key, key));
    auto stale = key;
    ++stale.generation.resources;
    REQUIRE(!can_publish(lifetime, stale, key));
    REQUIRE(!can_publish(lifetime, key, stale));
    lifetime.cancel();
    REQUIRE(token.stop_requested());
    REQUIRE(!can_publish(lifetime, key, key));

    const DrawPacketKey a{1, 2, 3, 4, 5}, b{1, 3, 3, 4, 5};
    REQUIRE(a < b);
    JobOutput<DrawPacketKey, std::vector<unsigned>> output{key, 0, {a}, {42}};
    REQUIRE(output.packets.front() == a);
    FrameMetrics metrics;
    REQUIRE(metric_text(metrics.draws) == "not_available");
    metrics.draws = 0;
    REQUIRE(metric_text(metrics.draws) == "0");
    metrics.gpu_ns = 100;
    REQUIRE(!usable_gpu_time(metrics));
    metrics.gpu_validity = GpuValidity::disjoint;
    REQUIRE(!usable_gpu_time(metrics));
    metrics.gpu_validity = GpuValidity::valid;
    REQUIRE(usable_gpu_time(metrics) == 100);
    std::cout << "render-mt contract tests passed\n";
}
