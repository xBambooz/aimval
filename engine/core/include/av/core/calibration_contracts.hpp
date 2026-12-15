#pragma once
// Agent 00 v2 product contract; schema v1. Worker-facing ABI; runtime disabled.
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace av::calibration {
inline constexpr unsigned schema_version = 1;
inline constexpr bool lab_enabled = false;
inline constexpr unsigned normal_trial_limit = 15;
inline constexpr unsigned extension_block_limit = 3;
inline constexpr unsigned baseline_blocks = 2, broad_blocks = 4, adaptive_blocks = 6, finalist_blocks = 3;
inline constexpr std::array<unsigned, 3> initial_core_quotas{12, 6, 4};
inline constexpr std::array<unsigned, 6> proposed_score_weights{25, 20, 15, 15, 15, 10};
inline constexpr bool aggregate_network_enabled = false;
inline constexpr unsigned max_input_samples = 65536;
inline constexpr unsigned max_sim_samples = 16384;
using TimeNs = std::uint64_t;
using Micrometers = std::int32_t;
enum class Key : std::uint16_t { w=0x1a, a=0x04, s=0x16, d=0x07 };
inline constexpr std::array movement_keys{Key::w, Key::a, Key::s, Key::d};
enum class Action { forward, left, backward, right, unbound };
enum class Evidence { unavailable, synthetic, replay_prediction, manual_self_report, native_verified };
enum class Support { unknown, unsupported, supported };
enum class Mode { benchmark_only, manual, wooting_verified };
enum class Status { unavailable, ok, denied, invalid, disconnected, mismatch, restore_required };
enum class DepthKind { unavailable, normalized, measured_um };
enum class Accuracy { unknown, eligible, ineligible };
enum class Phase { setup, practice, baseline, adaptation, candidate, finalist, map_validation, freestyle, compare };
enum class Rifle { vandal, phantom };
enum class CueKind { reversal, release_stop, micro_peek, wide_peek, forward_backward, diagonal, rest, freestyle };
enum class InvalidReason { none, missed_cue, accidental_input, overlap, missing_data, timeout, focus_loss, disconnect, wrong_context };
enum class Outcome { pending, recommend_candidate, baseline_wins, inconclusive, benchmark_only };
enum class Blinding { automatic_full, manual_partial, none };
enum class PersistMode { new_slot, explicit_overwrite };
enum class ConflictState { unknown, clear, active };
enum class SessionState { disabled, setup, backup, practice, testing, restore, extend_offer,
                          map_validation, results, completed, aborted, recovery_required };

struct MovementProfile {
    std::optional<Micrometers> ap_um;
    std::optional<bool> rt_enabled;
    std::optional<Micrometers> rt_press_um, rt_release_um;
    std::optional<bool> continuous_rt;
    bool operator==(const MovementProfile&) const = default;
};
// Canonical candidate comparison only. Never use to restore original values.
[[nodiscard]] inline MovementProfile effective_profile(MovementProfile p) {
    if (p.rt_enabled == false) {
        p.rt_press_um.reset(); p.rt_release_um.reset(); p.continuous_rt.reset();
    }
    return p;
}
struct FeatureCapability {
    Support support{Support::unknown};
    bool readable{}, writable{}, volatile_write{}, persistent_write{};
    std::optional<Micrometers> min_um, max_um, step_um;
};
struct DeviceCapabilities {
    unsigned version{schema_version};
    std::uint16_t vid{}, pid{};
    std::string firmware, transport, provenance;
    Mode mode{Mode::benchmark_only};
    FeatureCapability ap, rt_enable, rt_press, rt_release, continuous_rt;
    Support split_rt{Support::unknown}, analog_read{Support::unknown}, separate_slot{Support::unknown}, rollback{Support::unknown};
    ConflictState opposing_key_features{ConflictState::unknown};
    bool physical_wasd_mapping_verified{};
    std::optional<unsigned> measured_report_hz, advertised_report_hz;
};
struct Snapshot {
    // Opaque adapter recovery token, local-only. Full original state, not a candidate.
    std::string local_recovery_token;
    std::optional<unsigned> original_slot;
    std::string local_integrity_hash; // validates unrelated fields and original slot
    std::array<MovementProfile, 4> original_keys;
    bool complete{};
};
struct PreparedGroup {
    MovementProfile requested, canonical;
    bool valid{};
};
struct Readback {
    std::array<MovementProfile, 4> keys;
    bool complete{};
    [[nodiscard]] bool matches(const MovementProfile& expected) const {
        if (!complete) return false;
        if (!expected.ap_um || !expected.rt_enabled) return false;
        for (const auto& key : keys)
            if (effective_profile(key) != effective_profile(expected)) return false;
        return true;
    }
};
struct Device {
    std::uint64_t session_device_id{}; // ephemeral; never uploaded
    DeviceCapabilities capabilities;
};
struct InputSample {
    TimeNs arrival_ns{};
    std::optional<TimeNs> sample_ns; // only if provenance supports it
    std::optional<std::uint64_t> cue_id;
    std::uint64_t session_id{}, session_device_id{}, sequence{};
    Key key{Key::w};
    Action action{Action::unbound};
    DepthKind depth_kind{DepthKind::unavailable};
    std::optional<double> normalized_depth; // [0,1], not mm
    std::optional<Micrometers> measured_depth_um;
    std::string calibration_provenance;
    bool missing{true};
};
struct DigitalEdge {
    TimeNs arrival_ns{};
    std::uint64_t session_id{}, session_device_id{}, sequence{};
    Key key{Key::w};
    Action action{Action::unbound};
    bool down{}, missing{true};
    std::optional<std::uint64_t> cue_id;
};
struct SimSample {
    TimeNs consumed_ns{};
    std::uint64_t tick{}, session_id{};
    double velocity_x_mps{}, velocity_z_mps{}, horizontal_speed_mps{};
    double desired_x{}, desired_z{}; // dimensionless signed input axes
    std::optional<double> reference_speed_mps;
    std::optional<std::uint64_t> cue_id;
    Accuracy accuracy{Accuracy::unknown};
    std::string weapon_id;
    unsigned stance{};
    bool ads{}, airborne{}, tagged{}, crouched{}, walking{}, missing{true};
    std::optional<double> movement_error_deg, recoil_deg;
};
struct ShotEvent {
    SimSample sim;
    std::optional<double> base_error_deg, movement_error_deg, recoil_deg, final_spread_deg;
    std::optional<std::uint64_t> cue_id, target_id;
    bool hit{}, intended_shot{};
};
struct Cue { std::uint64_t id{}; TimeNs offset_ns{}; Action action{Action::unbound}; CueKind kind{CueKind::rest}; };
struct CueAttempt { std::uint64_t cue_id{}; InvalidReason invalid{InvalidReason::none}; bool valid{}, warmup{}; };
struct Quotas { unsigned reversal{}, stop_peek{}, ws_diagonal{}; };
struct MapContext { std::string map_id, scenario_id, bot_policy, loadout_id; std::uint64_t seed{}; unsigned difficulty{}, spawn_order{}; };
struct TrialPlan {
    unsigned version{schema_version};
    std::uint64_t seed{};
    Phase phase{Phase::practice};
    std::vector<Cue> cues;
    MovementProfile requested;
    std::optional<MovementProfile> baseline;
    std::string weapon_id, scenario_id, ruleset_id;
    Rifle rifle{Rifle::vandal};
    Quotas quotas;
    std::optional<MapContext> validation;
    unsigned valid_movement_quota{}; // zero = unset; cannot score
    bool blind{true}, exclude_warmup{true};
};
struct Interval { double lower{}, upper{}; double confidence_level{}; };
struct Metrics {
    unsigned valid_movements{}, rejected_movements{}, missing_samples{}, dropped_samples{};
    std::optional<double> cue_to_edge_ms, edge_to_consume_ms, eligible_entry_ms,
        eligible_window_ms, full_stop_ms, hit_rate, consistency_ms, score;
    std::optional<Interval> score_interval;
    std::optional<double> eligible_shot_rate, stopping_distance_m, overshoot_m, accidental_input_rate, p90_stop_ms;
    Quotas completed_quotas;
};
struct TrialResult {
    unsigned version{schema_version};
    TrialPlan plan;
    std::optional<Readback> readback;
    Metrics metrics;
    Evidence evidence{Evidence::unavailable};
    bool conclusive{};
    bool physical_test{}, asymmetric_baseline{}, coverage_complete{};
    std::vector<CueAttempt> attempts;
    std::optional<Metrics> freestyle_metrics, map_duel_metrics;
};
struct DecisionPolicy {
    unsigned valid_movement_quota{};
    Quotas quotas;
    unsigned scoring_version{}; // zero = unfrozen; scored sessions blocked
    unsigned maximum_extension_blocks{extension_block_limit};
    std::optional<double> minimum_score_delta, maximum_missing_fraction, confidence_level;
    // Coordinator and optimizer must freeze values before any scored sessions.
};
struct Consent {
    bool local_capture{}, volatile_write{}, persistent_write{}, anonymous_aggregate{}, local_history{}, explicit_overwrite{};
};
struct AggregateConsent { unsigned version{schema_version}; bool opted_in{}, preview_confirmed{}; };
struct AggregateSummary {
    unsigned version{schema_version};
    unsigned session_count{}, trial_count{};
    unsigned coarse_model_bucket{}, firmware_bucket{}, ap_bin{}, rt_press_bin{}, rt_release_bin{};
    std::optional<double> mean_score_delta;
    // No raw traces, device/session IDs, account IDs, or firmware serials.
};
struct ProPreset {
    std::string display_name, source_url, source_date, compatibility_note;
    std::string model, firmware, environment, source_type, sponsorship, transformation_note;
    Evidence evidence{Evidence::unavailable};
    MovementProfile profile;
    bool verified{}, compatible{}, historical{};
};
struct SessionView {
    SessionState state{SessionState::disabled};
    Mode mode{Mode::benchmark_only};
    std::optional<DeviceCapabilities> capabilities;
    Status backup{Status::unavailable}, restore{Status::unavailable};
    unsigned completed_trials{}, valid_movements{}, quota{};
    std::string weapon_id, validation_map, manual_instructions;
    Rifle rifle{Rifle::vandal};
    Blinding blinding{Blinding::automatic_full};
    Outcome outcome{Outcome::pending};
    ConflictState opposing_key_features{ConflictState::unknown};
    std::optional<MovementProfile> current_profile; // suppress during blinded testing
    std::optional<MovementProfile> profile_preview; // results only
    Quotas completed_quotas, target_quotas;
    unsigned invalid_attempts{};
    bool blind{true}, may_extend{}, may_compare{}, may_apply{}, history_available{}, paused{}, asymmetric_baseline{};
    std::optional<TrialResult> revealed_result;
};
struct DeviceAdapter {
    virtual ~DeviceAdapter() = default;
    virtual std::vector<Device> enumerate() = 0;
    virtual Status read_snapshot(const Device&, Snapshot&) = 0;
    virtual Status prepare(const Device&, const MovementProfile&, PreparedGroup&) = 0;
    virtual Status apply_volatile(const Device&, const PreparedGroup&, const Snapshot&, const Consent&) = 0;
    virtual Status readback(const Device&, Readback&) = 0;
    virtual Status restore(const Device&, const Snapshot&) = 0;
    virtual Status persist_new_slot(const Device&, const PreparedGroup&, const Snapshot&, const Consent&) = 0;
    virtual Status persist_overwrite(const Device&, const PreparedGroup&, const Snapshot&, const Consent&) = 0;
    virtual Status poll_analog(const Device&, std::span<InputSample>, unsigned& written) = 0;
};
struct ReplayPredictor {
    virtual ~ReplayPredictor() = default;
    virtual TrialResult predict(const TrialPlan&, std::span<const InputSample>,
                                std::span<const DigitalEdge>) = 0;
};
struct ScoreEngine {
    virtual ~ScoreEngine() = default;
    virtual TrialResult score(const TrialPlan&, std::span<const SimSample>,
                              std::span<const ShotEvent>, const DecisionPolicy&) = 0;
};
struct Optimizer {
    virtual ~Optimizer() = default;
    virtual std::optional<TrialPlan> next(std::span<const TrialResult>, const DecisionPolicy&) = 0;
};
struct HistoryStore {
    virtual ~HistoryStore() = default;
    virtual Status append(const TrialResult&) = 0;
    virtual std::vector<TrialResult> recent(unsigned limit) = 0;
    virtual Status erase_all() = 0;
    virtual Status export_local(std::string_view destination) = 0;
};
struct ProPresetCatalog {
    virtual ~ProPresetCatalog() = default;
    virtual std::vector<ProPreset> compatible(const DeviceCapabilities&) = 0;
};
struct SessionController {
    virtual ~SessionController() = default;
    virtual SessionView view() const = 0;
    virtual Status start(const TrialPlan&, const Consent&) = 0;
    virtual Status confirm_manual(const MovementProfile&) = 0;
    virtual Status extend(bool) = 0;
    virtual Status compare() = 0;
    virtual Status start_compare(const MovementProfile&, const MovementProfile&, Rifle, const Consent&) = 0;
    virtual Status pause(bool) = 0;
    virtual Status apply(const Consent&) = 0;
    virtual Status abort() = 0;
};
struct HubCard { const char* title; const char* route; bool available; };
inline constexpr std::array hub_cards{
    HubCard{"Keyboard Calibration", "calibration/keyboard", lab_enabled},
    HubCard{"Sensitivity Finder — Coming Soon", "", false}
};
} // namespace av::calibration
