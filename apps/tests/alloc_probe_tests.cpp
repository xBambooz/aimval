#include "../client/alloc_probe.hpp"

#include <doctest/doctest.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <thread>
#include <vector>

TEST_CASE("alloc probe reports opt-in state and snapshot deltas")
{
#ifndef AIMVAL_ALLOC_PROBE
    CHECK_FALSE(av::alloc_probe_enabled());
    const auto before = av::take_alloc_snapshot();
    const auto after = av::take_alloc_snapshot();
    const auto delta = av::diff_alloc_snapshot(before, after);
    CHECK(delta.alloc_count == 0);
    CHECK(delta.alloc_bytes == 0);
    CHECK(delta.free_count == 0);
#else
    REQUIRE(av::alloc_probe_enabled());

    SUBCASE("main thread positive control and free tracking")
    {
        const auto before = av::take_alloc_snapshot();
        {
            std::vector<std::uint8_t> buf(4096, 1);
            volatile std::uint8_t sink = buf[0];
            (void)sink;
        }
        const auto after = av::take_alloc_snapshot();
        const auto delta = av::diff_alloc_snapshot(before, after);
        CHECK(delta.alloc_count >= 1);
        CHECK(delta.alloc_bytes >= 4096);
        CHECK(delta.free_count >= 1);
    }

    SUBCASE("worker thread positive control")
    {
        const auto before = av::take_alloc_snapshot();
        std::thread worker([]() {
            std::vector<std::uint8_t> buf(4096, 2);
            volatile std::uint8_t sink = buf[4095];
            (void)sink;
        });
        worker.join();
        const auto after = av::take_alloc_snapshot();
        const auto delta = av::diff_alloc_snapshot(before, after);
        CHECK(delta.alloc_count >= 1);
        CHECK(delta.alloc_bytes >= 4096);
    }

    SUBCASE("zero-allocation negative control")
    {
        std::vector<std::uint8_t> buf(4096, 0);
        const auto before = av::take_alloc_snapshot();
        for (std::size_t i = 0; i < buf.size(); ++i) {
            buf[i] = static_cast<std::uint8_t>(i & 0xffU);
        }
        volatile std::uint8_t sink = buf[123];
        (void)sink;
        const auto after = av::take_alloc_snapshot();
        const auto delta = av::diff_alloc_snapshot(before, after);
        CHECK(delta.alloc_count == 0);
        CHECK(delta.alloc_bytes == 0);
        CHECK(delta.free_count == 0);
    }

    SUBCASE("aligned allocation and deletion semantics")
    {
        struct alignas(64) AlignedBlock {
            std::uint8_t bytes[128];
        };
        const auto before = av::take_alloc_snapshot();
        auto ptr = std::make_unique<AlignedBlock>();
        CHECK(reinterpret_cast<std::uintptr_t>(ptr.get()) % 64 == 0);
        ptr->bytes[0] = 42;
        const auto mid = av::take_alloc_snapshot();
        const auto alloc_delta = av::diff_alloc_snapshot(before, mid);
        CHECK(alloc_delta.alloc_count >= 1);
        CHECK(alloc_delta.alloc_bytes >= sizeof(AlignedBlock));
        ptr.reset();
        const auto after = av::take_alloc_snapshot();
        const auto full_delta = av::diff_alloc_snapshot(before, after);
        CHECK(full_delta.free_count >= 1);
    }

    SUBCASE("failed allocation and nullptr delete do not increment counters")
    {
        const auto before = av::take_alloc_snapshot();
        void* failed = ::operator new((std::numeric_limits<std::size_t>::max)(), std::nothrow);
        CHECK(failed == nullptr);
        void* failed_aligned = ::operator new(
            64, static_cast<std::align_val_t>(3), std::nothrow);
        CHECK(failed_aligned == nullptr);
        ::operator delete(nullptr);
        ::operator delete(nullptr, std::align_val_t{64});
        const auto after = av::take_alloc_snapshot();
        const auto delta = av::diff_alloc_snapshot(before, after);
        CHECK(delta.alloc_count == 0);
        CHECK(delta.alloc_bytes == 0);
        CHECK(delta.free_count == 0);
    }

    SUBCASE("benchmark JSON tagging marks instrumented output as non-comparable")
    {
        nlohmann::json run_entry = {{"fps", 1000.0}};
        av::append_run_alloc_fields(run_entry, {3, 4096, 2});
        CHECK(run_entry.at("alloc_count").get<std::uint64_t>() == 3);
        CHECK(run_entry.at("alloc_bytes").get<std::uint64_t>() == 4096);
        CHECK(run_entry.at("free_count").get<std::uint64_t>() == 2);

        nlohmann::json report = {{"reflex", "off"}, {"median_fps", 1000.0}};
        av::tag_bench_alloc_report(report, {10, 8192, 5});
        CHECK(report.at("alloc_probe").get<bool>() == true);
        CHECK(report.at("alloc_probe_timing_valid").get<bool>() == false);
        CHECK(report.at("reflex").get<std::string>() == "off (alloc_probe)");
        CHECK(report.at("warmup_alloc_count").get<std::uint64_t>() == 10);
        CHECK(report.at("warmup_alloc_bytes").get<std::uint64_t>() == 8192);
        CHECK(report.at("warmup_free_count").get<std::uint64_t>() == 5);
        CHECK(report.at("alloc_probe_unsupported").is_array());
        CHECK(report.at("alloc_probe_unsupported").size() == 5);
    }
#endif
}
