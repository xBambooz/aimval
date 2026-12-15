#include "av/core/calibration_contracts.hpp"
using namespace av::calibration;
static_assert(!lab_enabled);
static_assert(normal_trial_limit == 15);
static_assert(movement_keys.size() == 4);
static_assert(!hub_cards[0].available && !hub_cards[1].available);
int main() {
    MovementProfile p;
    p.ap_um = 300;
    p.rt_enabled = true;
    p.rt_press_um = 200;
    p.rt_release_um = 200;
    p.continuous_rt = false;
    Readback r;
    r.keys.fill(p);
    if (r.matches(p)) return 1;
    r.complete = true;
    if (!r.matches(p)) return 2;
    r.keys[3].ap_um = 400;
    if (r.matches(p)) return 3;
    if (Consent{}.local_capture || Consent{}.volatile_write ||
        Consent{}.persistent_write || AggregateConsent{}.opted_in) return 4;
    if (DeviceCapabilities{}.mode != Mode::benchmark_only) return 5;
    if (TrialResult{}.evidence != Evidence::unavailable ||
        TrialPlan{}.valid_movement_quota != 0) return 6;
    return 0;
}
