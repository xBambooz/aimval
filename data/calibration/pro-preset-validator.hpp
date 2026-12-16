#pragma once
// Proposed Agent 01 pure validation contract; no hardware operations.
// Coordinator to approve production location and registration.
#include <av/core/calibration_contracts.hpp>
namespace av::calibration::preset_research {
struct Provenance {
    bool current_values_verified{}, shared_wasd_verified{}, competitive_validity_verified{};
    bool source_date_verified{}, exact_model_match{}, exact_firmware_match{}, refresh_review_current{};
};
enum class Availability { browse_only, preview_only };
[[nodiscard]] inline bool on_lattice(const FeatureCapability& c, Micrometers v) {
    return c.support == Support::supported && c.min_um && c.max_um && c.step_um
        && *c.step_um > 0 && *c.min_um >= 0 && *c.max_um >= *c.min_um
        && v >= *c.min_um && v <= *c.max_um
        && (static_cast<std::int64_t>(v) - *c.min_um) % *c.step_um == 0;
}
[[nodiscard]] inline Availability availability(const ProPreset& row, const Provenance& p,
                                               const DeviceCapabilities& d) {
    const auto deny = Availability::browse_only;
    if (!row.verified || row.historical || row.source_url.empty() || row.source_date.empty()
        || row.model.empty() || row.firmware.empty() || row.environment.empty()
        || row.source_type.empty() || row.sponsorship.empty() || row.transformation_note.empty()
        || !p.current_values_verified || !p.shared_wasd_verified || !p.competitive_validity_verified
        || !p.source_date_verified || !p.exact_model_match || !p.exact_firmware_match
        || !p.refresh_review_current || d.mode != Mode::wooting_verified
        || d.version != schema_version || !d.vid || !d.pid || d.firmware.empty()
        || d.transport.empty() || d.provenance.empty() || row.firmware != d.firmware
        || !d.physical_wasd_mapping_verified || d.opposing_key_features != ConflictState::clear
        || d.rollback != Support::supported) return deny;
    const auto ready = [](const FeatureCapability& c) {
        return c.support == Support::supported && c.readable && c.writable && c.volatile_write;
    };
    const auto& v = row.profile;
    if (!v.ap_um || !v.rt_enabled || !ready(d.ap) || !on_lattice(d.ap, *v.ap_um)
        || !ready(d.rt_enable)) return deny;
    if (*v.rt_enabled) {
        if (!v.rt_press_um || !v.rt_release_um || !ready(d.rt_press) || !ready(d.rt_release)
            || !on_lattice(d.rt_press, *v.rt_press_um) || !on_lattice(d.rt_release, *v.rt_release_um)
            || d.split_rt == Support::unknown
            || (d.split_rt == Support::unsupported && v.rt_press_um != v.rt_release_um)) return deny;
        if (d.continuous_rt.support == Support::supported) {
            if (!v.continuous_rt || !ready(d.continuous_rt)) return deny;
        } else if (d.continuous_rt.support != Support::unsupported || v.continuous_rt.has_value()) {
            return deny;
        }
    } else if (v.rt_press_um || v.rt_release_um || v.continuous_rt) {
        return deny; // serialized candidates must be canonical
    }
    return Availability::preview_only; // NOT consent, prepare, write or persist authorization
}
}
