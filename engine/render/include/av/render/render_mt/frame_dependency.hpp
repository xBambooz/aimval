#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>

namespace av::render_mt {

// Fixed CPU preparation dependencies. The existing render owner retains all
// uploads, D3D commands, UI and Present. No frame queue or nested pool dispatch.
enum class PrepNode : std::uint8_t { visibility, pose, effects, tracers, packets, count };
constexpr std::size_t prep_count = static_cast<std::size_t>(PrepNode::count);
constexpr std::size_t prep_index(PrepNode n) noexcept { return static_cast<std::size_t>(n); }
constexpr unsigned prep_bit(PrepNode n) noexcept { return 1u << prep_index(n); }
enum class ScheduleStatus { rejected, cancelled, preparation_failed, submitted };
struct ScheduleResult {
    ScheduleStatus status{ScheduleStatus::rejected};
    unsigned serial_nodes{}, dispatched_nodes{}, completed_nodes{};
};

// Key is Phase 00 FrameKey when integrated. Snapshot is owning/frozen by
// contract (const alone does not freeze referenced internals).
// current(key) is owner-only and must serialize invalidation with submission.
// prepare(node, snapshot, token) writes only that node's output, returns true
// on success, and must not call the pool recursively or issue D3D commands.
// dispatch(span, callback, token) must invoke every listed node exactly once,
// join all callbacks before returning (also on throw), and return false if
// cancelled. The span and callback may not escape. No result is published by
// this scheduler until all preparation has joined and current(key) succeeds.
// submit(snapshot) is the existing owner-only ordered rendering path; once it
// starts, exceptions propagate, never retry via legacy after GPU side effects.
template<class Key, class Snapshot, class Current, class Prepare, class Dispatch, class Submit>
ScheduleResult schedule_frame(const Key& key, std::shared_ptr<const Snapshot> snapshot,
                              unsigned parallel_mask, std::stop_token stop,
                              Current&& current, Prepare&& prepare,
                              Dispatch&& dispatch, Submit&& submit) {
    ScheduleResult result;
    constexpr unsigned allowed = (1u << prep_count) - 1u;
    if (!snapshot || (parallel_mask & ~allowed) || !current(key)) return result;
    auto valid = [&] { return !stop.stop_requested() && current(key); };
    std::array<bool, prep_count> completed{};
    auto run_wave = [&](std::span<const PrepNode> wave) {
        if (!valid()) { result.status = ScheduleStatus::cancelled; return false; }
        std::array<PrepNode, prep_count> pending{};
        std::size_t count = 0;
        for (auto node : wave) {
            if (parallel_mask & prep_bit(node)) pending[count++] = node;
            else {
                result.serial_nodes |= prep_bit(node);
                completed[prep_index(node)] = prepare(node, *snapshot, stop);
                if (!completed[prep_index(node)]) break;
            }
        }
        // A failed serial node aborts without admitting any worker jobs.
        for (auto node : wave)
            if (!(parallel_mask & prep_bit(node)) && !completed[prep_index(node)]) {
                result.status = valid() ? ScheduleStatus::preparation_failed : ScheduleStatus::cancelled;
                return false;
            }
        if (!valid()) { result.status = ScheduleStatus::cancelled; return false; }
        if (count) {
            for (std::size_t i = 0; i < count; ++i) result.dispatched_nodes |= prep_bit(pending[i]);
            const bool joined = dispatch(std::span<const PrepNode>(pending.data(), count),
                [&](PrepNode node) { completed[prep_index(node)] = prepare(node, *snapshot, stop); }, stop);
            if (!joined) { result.status = ScheduleStatus::cancelled; return false; }
        }
        for (auto node : wave)
            if (completed[prep_index(node)]) result.completed_nodes |= prep_bit(node);
        if (!valid()) { result.status = ScheduleStatus::cancelled; return false; }
        for (auto node : wave)
            if (!completed[prep_index(node)]) { result.status = ScheduleStatus::preparation_failed; return false; }
        return true;
    };
    constexpr std::array first{PrepNode::visibility, PrepNode::pose, PrepNode::effects};
    constexpr std::array second{PrepNode::tracers}; // consumes resolved muzzle sockets
    constexpr std::array third{PrepNode::packets};  // visibility and prepared outputs
    if (!run_wave(first) || !run_wave(second) || !run_wave(third)) return result;
    if (!valid()) { result.status = ScheduleStatus::cancelled; return result; }
    submit(*snapshot);
    result.status = ScheduleStatus::submitted;
    return result;
}
} // namespace av::render_mt
