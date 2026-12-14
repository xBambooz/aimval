#pragma once

#include "av/core/json.hpp"

#include <cstdint>
#include <string>

namespace av {

struct AllocSnapshot {
    std::uint64_t alloc_count = 0;
    std::uint64_t alloc_bytes = 0;
    std::uint64_t free_count = 0;
};

struct AllocDelta {
    std::uint64_t alloc_count = 0;
    std::uint64_t alloc_bytes = 0;
    std::uint64_t free_count = 0;
};

[[nodiscard]] constexpr bool alloc_probe_enabled() noexcept
{
#ifdef AIMVAL_ALLOC_PROBE
    return true;
#else
    return false;
#endif
}

#ifdef AIMVAL_ALLOC_PROBE
[[nodiscard]] AllocSnapshot take_alloc_snapshot() noexcept;
#else
[[nodiscard]] inline AllocSnapshot take_alloc_snapshot() noexcept
{
    return {};
}
#endif

[[nodiscard]] inline AllocDelta diff_alloc_snapshot(const AllocSnapshot& before,
                                                    const AllocSnapshot& after) noexcept
{
    return {
        after.alloc_count >= before.alloc_count ? after.alloc_count - before.alloc_count : 0,
        after.alloc_bytes >= before.alloc_bytes ? after.alloc_bytes - before.alloc_bytes : 0,
        after.free_count >= before.free_count ? after.free_count - before.free_count : 0,
    };
}

inline void append_run_alloc_fields(nlohmann::json& run_entry, const AllocDelta& delta)
{
    if (!alloc_probe_enabled()) {
        return;
    }
    run_entry["alloc_count"] = delta.alloc_count;
    run_entry["alloc_bytes"] = delta.alloc_bytes;
    run_entry["free_count"] = delta.free_count;
}

inline void tag_bench_alloc_report(nlohmann::json& report, const AllocDelta& warmup_delta)
{
    if (!alloc_probe_enabled()) {
        return;
    }
    report["alloc_probe"] = true;
    report["alloc_probe_mode"] = "process_wide_cpp_new";
    report["alloc_probe_timing_valid"] = false;
    report["alloc_probe_unsupported"] = nlohmann::json::array({
        "win32_heap_virtual_com_alloc",
        "d3d11_dxgi_driver",
        "c_malloc_deps",
        "vcpkg_shared_dlls",
        "rust_av_pack",
    });
    report["warmup_alloc_count"] = warmup_delta.alloc_count;
    report["warmup_alloc_bytes"] = warmup_delta.alloc_bytes;
    report["warmup_free_count"] = warmup_delta.free_count;
    // Mark a compatibility key so timing comparison gates (check-bench.py) reject instrumented runs.
    if (report.contains("reflex") && report["reflex"].is_string()) {
        report["reflex"] = report["reflex"].get<std::string>() + " (alloc_probe)";
    }
}

}  // namespace av
