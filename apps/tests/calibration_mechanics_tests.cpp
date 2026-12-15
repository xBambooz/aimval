#include "../../data/calibration/pro-preset-validator.hpp"
#include <cstdlib>
using namespace av::calibration;
using namespace av::calibration::preset_research;
void expect(bool v) { if (!v) std::abort(); }
int main() {
    // All fixtures are synthetic; none is a real pro profile or hardware claim.
    ProPreset row;
    row.verified=true; row.model="synthetic"; row.firmware="synthetic";
    row.source_url="https://example.invalid"; row.source_date="2026-12-15";
    row.source_type="fixture"; row.environment="unknown"; row.sponsorship="unknown";
    row.transformation_note="shared WASD only"; row.profile={300,true,200,200,false};
    Provenance p{true,true,true,true,true,true,true};
    DeviceCapabilities d;
    d.vid=1; d.pid=1; d.firmware="synthetic"; d.transport="fixture"; d.provenance="fixture";
    d.mode=Mode::wooting_verified; d.physical_wasd_mapping_verified=true;
    d.rollback=Support::supported; d.opposing_key_features=ConflictState::clear;
    d.split_rt=Support::supported;
    FeatureCapability c; c.support=Support::supported; c.readable=true; c.writable=true;
    c.volatile_write=true; c.min_um=100; c.max_um=4000; c.step_um=100;
    d.ap=d.rt_enable=d.rt_press=d.rt_release=d.continuous_rt=c;
    const auto ok=[&]{return availability(row,p,d)==Availability::preview_only;};
    expect(ok());
    p.shared_wasd_verified=false; expect(!ok()); p.shared_wasd_verified=true;
    p.current_values_verified=false; expect(!ok()); p.current_values_verified=true;
    p.refresh_review_current=false; expect(!ok()); p.refresh_review_current=true;
    row.historical=true; expect(!ok()); row.historical=false;
    row.profile.ap_um=350; expect(!ok()); row.profile.ap_um=300;
    row.profile.rt_press_um.reset(); expect(!ok()); row.profile.rt_press_um=200;
    d.opposing_key_features=ConflictState::unknown; expect(!ok()); d.opposing_key_features=ConflictState::clear;
    d.split_rt=Support::unsupported; row.profile.rt_release_um=300; expect(!ok()); row.profile.rt_release_um=200;
    d.mode=Mode::manual; expect(!ok()); d.mode=Mode::wooting_verified;
    row.profile={300,false,200,200,false}; expect(!ok());
    row.profile=effective_profile(row.profile); expect(ok());
    row.profile.rt_enabled.reset(); expect(!ok());
}
