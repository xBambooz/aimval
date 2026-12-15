#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <algorithm>

namespace av::render_mt {
// Policy only: support is necessary, never sufficient to activate the stage.
struct DeferredCaps { bool queried{}, command_lists{}, concurrent_creates{}, single_threaded{}; };
constexpr bool allow_deferred(DeferredCaps c, bool requested, bool validated) noexcept {
    return requested && validated && c.queried && c.command_lists && !c.single_threaded;
}
inline constexpr std::size_t max_record_chunks = 32;
inline constexpr std::size_t max_record_lanes = 64;
struct RecordChunk { std::size_t begin{}, end{}; };
struct RecordPlan {
    std::array<RecordChunk, max_record_chunks> chunks{};
    std::size_t count{};
};
// Stable contiguous ranges; no sorting, no splitting small passes.
constexpr RecordPlan plan_recording(std::size_t packets, std::size_t min_packets,
                                     std::size_t limit) noexcept {
    RecordPlan p;
    if (!min_packets || !limit || packets / min_packets < 2) return p;
    p.count = std::min({packets / min_packets, limit, max_record_chunks});
    if (p.count < 2) return {};
    const auto size = packets / p.count, extra = packets % p.count;
    std::size_t begin = 0;
    for (std::size_t i = 0; i < p.count; ++i) {
        const auto end = begin + size + (i < extra ? 1 : 0);
        p.chunks[i] = {begin, end};
        begin = end;
    }
    return p;
}
enum class RecordResult { serial_fallback, stale, submitted, device_lost, invalid_owner };
// The owner may fall back only when nothing has been submitted and inputs
// remain current. A stale pass must be rebuilt, never replayed.
constexpr RecordResult decide_recording(bool current, bool complete,
                                        bool healthy) noexcept {
    if (!healthy) return RecordResult::device_lost;
    if (!current) return RecordResult::stale;
    return complete ? RecordResult::submitted : RecordResult::serial_fallback;
}
constexpr bool may_fallback(RecordResult result) noexcept {
    return result == RecordResult::serial_fallback;
}
} // namespace av::render_mt
