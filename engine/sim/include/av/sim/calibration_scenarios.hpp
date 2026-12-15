#pragma once
// SPDX-License-Identifier: MIT
#include <av/core/calibration_contracts.hpp>
#include <array>
#include <optional>
#include <span>
#include <vector>

namespace av::calibration::scenarios {
enum class Task { rest, travel_release, reversal, release_stop, micro_peek, wide_peek,
                  forward_backward, diagonal };
enum class Context { standing, walking, crouched, ads };
struct ScheduledCue {
    Cue cue;
    Task task{};
    Action initial{Action::unbound};
    Action secondary{Action::unbound}; // diagonal only
    bool shoot{};
    Context context{Context::standing};
    unsigned bucket{0}; // stable balanced quota slot; 0 = unscored
};
struct CorePolicy {
    Quotas quotas{initial_core_quotas[0], initial_core_quotas[1], initial_core_quotas[2]};
    TimeNs settling_ns{7'000'000'000ULL};
    TimeNs min_gap_ns{1'000'000'000ULL}, max_gap_ns{2'500'000'000ULL};
    TimeNs attempt_timeout_ns{12'000'000'000ULL}, safety_timeout_ns{240'000'000'000ULL};
    unsigned max_attempts{256};
};
[[nodiscard]] bool valid_policy(const CorePolicy&) noexcept;
// Deterministic across standard libraries; offsets are minimum active-time gaps
// from previous attempt completion, not fixed-time success criteria.
[[nodiscard]] std::vector<ScheduledCue> core_round(std::uint64_t seed, unsigned round,
                                                   const CorePolicy&);
enum class State { settling, ready, active, paused, complete, aborted };
struct Gate { bool offline{}, focused{}, capture_allowed{}, device_writing{}; };
class CoreTrial {
public:
    CoreTrial(std::uint64_t seed, CorePolicy policy, bool warmup = false);
    // elapsed is monotonic active session time excluding pauses. Caller must
    // discard outstanding samples on interruption and reestablish gate.
    [[nodiscard]] std::optional<ScheduledCue> next(TimeNs elapsed, Gate);
    [[nodiscard]] bool finish(std::uint64_t id, InvalidReason reason, TimeNs elapsed);
    void pause(TimeNs elapsed, InvalidReason reason);
    [[nodiscard]] bool resume(TimeNs elapsed, Gate);
    void abort(TimeNs elapsed);
    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] Quotas completed() const noexcept { return completed_; }
    [[nodiscard]] const std::vector<CueAttempt>& attempts() const noexcept { return attempts_; }
private:
    void close(InvalidReason reason, TimeNs elapsed);
    CorePolicy policy_;
    std::uint64_t seed_;
    bool warmup_;
    State state_{State::settling};
    TimeNs last_{}, ready_at_{}, started_{}, deadline_{};
    unsigned round_{}, index_{};
    std::vector<ScheduledCue> queue_;
    std::optional<ScheduledCue> active_;
    std::vector<bool> fulfilled_;
    Quotas completed_;
    std::vector<CueAttempt> attempts_;
};

struct Window {
    std::optional<TimeNs> entry_ns, exit_ns, full_stop_ns;
    std::optional<double> signed_displacement_m, stopping_distance_m, overshoot_m;
    bool left_censored{}, right_censored{}, missing{};
};
// SimSample.accuracy must be supplied by the actual weapon movement predicate.
// No inferred threshold. Axis is the world-space unit direction of initial motion.
// Distance is tick-sampled trapezoidal integration, not position ground truth.
// Requires contiguous ticks and a sample at/before edge; unknown/gaps invalidate.
[[nodiscard]] Window measure_window(std::span<const SimSample> samples, TimeNs edge,
                                    double axis_x, double axis_z, double stop_epsilon_mps);
[[nodiscard]] bool same_map_context(const MapContext&, const MapContext&) noexcept;
} // namespace av::calibration::scenarios
