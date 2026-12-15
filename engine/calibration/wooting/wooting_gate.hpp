#pragma once
// AimVal MIT, independent source. No vendor packet encoder or hardware writes.
#include "../device/device_safety.hpp"
#include <cmath>

namespace av::calibration::wooting {
enum class Model { original_60he, he60_plus, he80, he60_v2, unknown };
inline constexpr std::array priority{Model::original_60he, Model::he60_plus,
    Model::he80, Model::he60_v2};
struct ExactIdentity {
    Model model{Model::unknown};
    std::uint16_t vid{}, pid{};
    std::string firmware, transport;
    bool operator==(const ExactIdentity&) const = default;
};
struct VerifiedConfig {
    ExactIdentity identity;
    std::string evidence_id;
};
// This is a release gate, not a list of recognized USB devices. Empty until
// native capture, full profile preservation and durable recovery are proven.
inline constexpr std::array<VerifiedConfig,0> verified_config{};
inline bool configuration_allowed(const ExactIdentity& id) {
    if (id.model == Model::unknown || !id.vid || !id.pid ||
        id.firmware.empty() || id.transport.empty()) return false;
    for (const auto& e : verified_config)
        if (e.identity == id && !e.evidence_id.empty()) return true;
    return false;
}
// Decoded semantic fixture (not a vendor report format). A missing override
// means inheritance ONLY after a complete, source-backed override table read.
struct ProfileObservation {
    std::optional<unsigned> active_slot;
    MovementProfile base;
    std::array<MovementProfile,4> overrides;
    bool complete_profile{}, complete_override_table{}, physical_wasd{};
    ConflictState conflicts{ConflictState::unknown};
    std::string unrelated_digest, recovery_token;
};
template<class T> inline std::optional<T> inherited(
    const std::optional<T>& base, const std::optional<T>& override_value) {
    return override_value.has_value() ? override_value : base;
}
inline MovementProfile resolve(const MovementProfile& base, const MovementProfile& o) {
    return {inherited(base.ap_um,o.ap_um), inherited(base.rt_enabled,o.rt_enabled),
        inherited(base.rt_press_um,o.rt_press_um), inherited(base.rt_release_um,o.rt_release_um),
        inherited(base.continuous_rt,o.continuous_rt)};
}
inline std::optional<Snapshot> observed_snapshot(const ProfileObservation& p,
                                                   const DeviceCapabilities& caps) {
    if (!p.complete_profile || !p.complete_override_table || !p.active_slot ||
        !p.physical_wasd || !caps.physical_wasd_mapping_verified ||
        p.conflicts != ConflictState::clear || caps.opposing_key_features != ConflictState::clear ||
        p.unrelated_digest.empty() || p.recovery_token.empty()) return {};
    Snapshot s{p.recovery_token,p.active_slot,p.unrelated_digest,{},false};
    for (std::size_t i=0;i<s.original_keys.size();++i)
        s.original_keys[i]=resolve(p.base,p.overrides[i]);
    s.complete=device::complete_keys(caps,s.original_keys);
    if (!s.complete) return {};
    return s;
}
// Semantic verification only: exact override representation and complete raw
// backup must ALSO be checked by future vendor transport before journal clear.
inline bool group_verified(const Snapshot& original, const Snapshot& actual,
                           const PreparedGroup& group, const DeviceCapabilities& caps) {
    if (!original.complete || !actual.complete || !group.valid ||
        original.original_slot != actual.original_slot ||
        original.local_recovery_token != actual.local_recovery_token ||
        original.local_integrity_hash != actual.local_integrity_hash ||
        !device::complete_keys(caps,actual.original_keys)) return false;
    const auto prepared=device::prepare_group(caps,group.requested);
    if (!prepared.valid || prepared.canonical != group.canonical) return false;
    for (std::size_t i=0;i<actual.original_keys.size();++i) {
        auto expected=original.original_keys[i];
        expected.ap_um=group.canonical.ap_um;
        expected.rt_enabled=group.canonical.rt_enabled;
        if (group.canonical.rt_enabled == true) {
            expected.rt_press_um=group.canonical.rt_press_um;
            expected.rt_release_um=group.canonical.rt_release_um;
            if (group.canonical.continuous_rt.has_value())
                expected.continuous_rt=group.canonical.continuous_rt;
        }
        if (actual.original_keys[i] != expected) return false;
    }
    return true;
}
// SDK values are normalized, not physical travel. Negative return values
// are SDK errors. No inference of device sample timestamp or polling rate.
inline std::optional<double> normalized(float v) {
    if (!std::isfinite(v) || v<0.f || v>1.f) return {};
    return static_cast<double>(v);
}
// Deliberately closed adapter for controller integration. No SDK loaded,
// enumeration or analog polling until explicit offline capture lifecycle and
// pinned vendor ABI are implemented. Delegate manual UX to Agent 03/06.
class GatedAdapter final : public DeviceAdapter {
public:
    std::vector<Device> enumerate() override { return {}; }
    Status read_snapshot(const Device&,Snapshot& s) override {s={};return Status::unavailable;}
    Status prepare(const Device&,const MovementProfile&,PreparedGroup& g) override {g={};return Status::unavailable;}
    Status apply_volatile(const Device&,const PreparedGroup&,const Snapshot&,const Consent&) override {return Status::denied;}
    Status readback(const Device&,Readback& r) override {r={};return Status::unavailable;}
    Status restore(const Device&,const Snapshot&) override {return Status::restore_required;}
    Status persist_new_slot(const Device&,const PreparedGroup&,const Snapshot&,const Consent&) override {return Status::denied;}
    Status persist_overwrite(const Device&,const PreparedGroup&,const Snapshot&,const Consent&) override {return Status::denied;}
    Status poll_analog(const Device&,std::span<InputSample>,unsigned& written) override {written=0;return Status::unavailable;}
};
} // namespace av::calibration::wooting
