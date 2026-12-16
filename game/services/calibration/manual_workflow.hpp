#pragma once
// AimVal MIT. Offline controller-side guidance; no hardware I/O.
#include "../../../engine/calibration/device/device_safety.hpp"

namespace av::calibration::services {
enum class ManualState { setup, benchmark, ready, vendor_change, adaptation,
                         testing, restore, restored, recovery_required };
enum class Vendor { generic, wooting, keychron, razer, drunkdeer, nuphy, steelseries, logitech };
inline std::string_view vendor_guidance(Vendor v) {
    switch (v) {
    case Vendor::wooting: return "In your existing Wootility profile, use per-key actuation and Rapid Trigger controls for WASD only. Verify split and continuous availability.";
    case Vendor::keychron: return "In Launcher HE Mode, select WASD in Actuation Distance and Rapid Trigger. Do not toggle global RT if it affects other keys.";
    case Vendor::razer: return "In Synapse Actuation on a compatible analog model, select WASD and check upstroke/downstroke controls.";
    case Vendor::drunkdeer: return "Consult your exact model's Performance settings. Confirm individual WASD selection before changing anything.";
    case Vendor::nuphy: return "Consult the exact model's NuPhyIO HE controls. Confirm individual WASD selection before changing anything.";
    case Vendor::steelseries: return "Consult your model's GG documentation. Do not use a global RT shortcut.";
    case Vendor::logitech: return "Consult your exact model's G HUB documentation. Confirm individual WASD selection and RT support.";
    default: return "Use your manufacturer's existing software; if any field or WASD-only selection is unknown, do not change it.";
    }
}
// Capabilities below are self-reported, never a native allowlist. Unknown
// active fields are rejected. No per-key optimization; original may differ.
struct ManualCapabilities {
    bool adjustable{}, wasd_only{}, profile_backup{};
    Support ap{Support::unknown}, rt{Support::unknown}, split{Support::unknown},
            continuous{Support::unknown};
    bool overwrite_confirmed{};
};
inline bool nonnegative(const MovementProfile& p) {
    return (!p.ap_um || *p.ap_um >= 0) && (!p.rt_press_um || *p.rt_press_um >= 0)
        && (!p.rt_release_um || *p.rt_release_um >= 0);
}
inline bool manual_values(const MovementProfile& p, const ManualCapabilities& c,
                          bool original) {
    if (!nonnegative(p) || c.ap != Support::supported || c.rt != Support::supported ||
        !p.ap_um || !p.rt_enabled || c.split == Support::unknown ||
        c.continuous == Support::unknown) return false;
    if (original || *p.rt_enabled) {
        if (!p.rt_press_um || !p.rt_release_um ||
            (c.split == Support::unsupported && p.rt_press_um != p.rt_release_um)) return false;
        if ((c.continuous == Support::supported) != p.continuous_rt.has_value()) return false;
    }
    return true;
}
class ManualWorkflow {
    device::ManualAdapter adapter_;
    ManualCapabilities caps_;
    ManualState state_{ManualState::setup};
    std::optional<std::array<MovementProfile,4>> original_;
    bool focused_{true}, aborting_{};
public:
    ManualWorkflow(Device d, ManualCapabilities caps)
        : adapter_(std::move(d),caps.adjustable), caps_(caps) {}
    ManualState state() const { return state_; }
    Mode mode() const { return caps_.adjustable ? Mode::manual : Mode::benchmark_only; }
    Evidence evidence() const { return adapter_.evidence(); }
    Blinding blinding() const { return Blinding::manual_partial; }
    bool can_reveal() const { return state_ == ManualState::restored && !aborting_; }
    bool can_score() const { return focused_ && state_ == ManualState::testing; }
    bool can_benchmark() const { return focused_ && state_ == ManualState::benchmark; }
    bool begin(const std::array<MovementProfile,4>& original, bool conflicts_clear,
               bool mapping_confirmed, bool backup_recorded) {
        if (state_ != ManualState::setup || !focused_ || !conflicts_clear || !mapping_confirmed)
            return false;
        if (!caps_.adjustable) { state_ = ManualState::benchmark; return true; }
        if (!caps_.wasd_only || !backup_recorded ||
            (!caps_.profile_backup && !caps_.overwrite_confirmed)) return false;
        for (const auto& p:original) if (!manual_values(p,caps_,true)) return false;
        if (!adapter_.report_original(original,conflicts_clear,mapping_confirmed)) return false;
        original_=original; state_=ManualState::ready; return true;
    }
    bool request(MovementProfile p) {
        if (state_ != ManualState::ready || !focused_ || !manual_values(p,caps_,false)
            || !adapter_.request_candidate(p)) return false;
        state_=ManualState::vendor_change; return true;
    }
    // Candidate only exposed for vendor instructions, never score/rank.
    std::optional<MovementProfile> pending_instruction() const {
        return state_ == ManualState::vendor_change ? adapter_.requested() : std::nullopt;
    }
    std::optional<std::array<MovementProfile,4>> restore_instruction() const {
        return state_ == ManualState::restore || state_ == ManualState::recovery_required
            ? original_ : std::nullopt;
    }
    void focus(bool value) {
        focused_=value;
        // Expected vendor focus transition is not a trial. Unexpected loss
        // during adaptation/testing invalidates the block and demands restore.
        if (!value && (state_==ManualState::adaptation || state_==ManualState::testing ||
            (state_==ManualState::ready && restore_pending())))
            cancel();
    }
    bool confirm(const std::array<MovementProfile,4>& values, bool same_profile,
                 bool conflicts_clear, bool mapping_confirmed) {
        if (!focused_ || state_!=ManualState::vendor_change || !same_profile ||
            !conflicts_clear || !mapping_confirmed) return false;
        for (const auto& p:values) if (!manual_values(p,caps_,false)) return false;
        if (!adapter_.confirm_candidate(values)) return false;
        state_=ManualState::adaptation; return true;
    }
    bool adaptation_done() {
        if (!focused_ || state_!=ManualState::adaptation) return false;
        state_=ManualState::testing; return true;
    }
    bool block_finished() {
        if (!can_score()) return false;
        state_=ManualState::ready; return true;
    }
    void finish() {
        if (state_==ManualState::benchmark) state_=ManualState::restored;
        if (original_ && state_ == ManualState::ready)
            state_ = restore_pending() ? ManualState::restore : ManualState::restored;
    }
    void cancel() {
        if (state_ == ManualState::restored) return;
        aborting_=true;
        state_=restore_pending() ? ManualState::restore : ManualState::restored;
    }
    bool confirm_restore(const std::array<MovementProfile,4>& values, bool original_profile) {
        if (!focused_ || !original_profile ||
            (state_!=ManualState::restore && state_!=ManualState::recovery_required)) return false;
        if (!adapter_.confirm_restoration(values)) {
            state_=ManualState::recovery_required; return false;
        }
        state_=ManualState::restored; return true;
    }
    bool restore_pending() const {
        return original_.has_value() && !adapter_.restoration_confirmed();
    }
};
} // namespace av::calibration::services
