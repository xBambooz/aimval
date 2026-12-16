#pragma once
#include <av/core/calibration_contracts.hpp>
#include <cmath>
#include <optional>
#include <sstream>
#include <locale>
namespace av::calibration::services {
// Proposed schema for coordinator/privacy review. No arbitrary strings or IDs.
enum class CoarseDevice : unsigned { unknown, fixed, magnetic, optical, other_adjustable };
struct AggregatePayload {
    CoarseDevice device{CoarseDevice::unknown};
    unsigned supported_mask{}; // AP=1, RT=2, split=4, continuous=8
    unsigned sessions{}, trials{};
    std::optional<unsigned> ap_bin, press_bin, release_bin; // 500um bins
    std::optional<bool> rt, continuous;
    std::optional<int> delta_bin; // rounded score delta, proposed integer unit
    bool operator==(const AggregatePayload&) const = default;
};
inline bool valid_payload(const AggregatePayload& p) {
    const auto bin=[](auto x){return !x || *x<=20;};
    return static_cast<unsigned>(p.device)<=4 && p.supported_mask<=15 &&
        p.sessions>0 && p.sessions<=100 && p.trials>=p.sessions && p.trials<=1800 &&
        bin(p.ap_bin) && bin(p.press_bin) && bin(p.release_bin) &&
        (!p.ap_bin || (p.supported_mask&1)) && (!p.rt || (p.supported_mask&2)) &&
        (!(p.supported_mask&12) || (p.supported_mask&2)) &&
        ((!p.press_bin && !p.release_bin && !p.continuous) || p.rt==true) &&
        (!p.continuous || (p.supported_mask&8)) &&
        ((p.supported_mask&4) || p.press_bin==p.release_bin) &&
        (!p.delta_bin || (*p.delta_bin>=-100 && *p.delta_bin<=100));
}
inline std::optional<unsigned> distance_bin(std::optional<Micrometers> x) {
    if (!x || *x<0 || *x>10000) return {};
    return static_cast<unsigned>(*x)/500;
}
inline std::optional<std::string> payload_preview(const AggregatePayload& p) {
    if (!valid_payload(p)) return {};
    std::ostringstream o; o.imbue(std::locale::classic());
    o << "{\"version\":1,\"device_class\":" << static_cast<unsigned>(p.device)
      << ",\"supported_mask\":" << p.supported_mask << ",\"session_count\":" << p.sessions
      << ",\"trial_count\":" << p.trials;
    const auto field=[&](const char* key,auto x) {if(x) o << ",\"" << key << "\":" << +*x;};
    field("ap_bin",p.ap_bin); field("rt_press_bin",p.press_bin); field("rt_release_bin",p.release_bin);
    if(p.rt) o << ",\"rt_enabled\":" << (*p.rt?"true":"false");
    if(p.continuous) o << ",\"continuous_rt\":" << (*p.continuous?"true":"false");
    field("score_delta_bin",p.delta_bin); o << '}';
    return o.str();
}
// Local-only opt-in preview. No URL parameter, HTTP client, timer, thread,
// retry scheduler or callback accepting a destination. No persisted consent.
class AggregateGate {
    bool opted_in_{};
    std::optional<AggregatePayload> displayed_, queued_;
public:
    static constexpr bool network_available = false;
    bool opted_in() const {return opted_in_;}
    void set_consent(bool yes) { if(!yes) revoke(); else opted_in_=true; }
    std::optional<std::string> preview(const AggregatePayload& p) {
        displayed_.reset(); queued_.reset();
        auto bytes=payload_preview(p); if(bytes) displayed_=p; return bytes;
    }
    bool confirm(const AggregatePayload& p) {
        if(!opted_in_ || !displayed_ || *displayed_!=p || !valid_payload(p)) return false;
        queued_=p; displayed_.reset(); return true;
    }
    bool queued() const {return queued_.has_value();}
    void revoke() {opted_in_=false; displayed_.reset(); queued_.reset();}
    Status attempt_send() const {return Status::denied;} // unconditional, even with consent
};
static_assert(!aggregate_network_enabled);
} // namespace av::calibration::services
