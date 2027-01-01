#include "procedural.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <glm/gtc/matrix_transform.hpp>

namespace av::vm {
namespace {

constexpr float kTargetScale = 0.75f;
constexpr float kSpringStep = 1.0f / 60.0f;
constexpr int kSpringMaxSteps = 4;
constexpr float kSpringMaxAccum = 0.1f;
constexpr float kSpringSnapX = 0.001f;
constexpr float kSpringSnapV = 0.01f;

constexpr float kLandShakeIn = 0.05f;
constexpr float kLandShakeOut = 0.125f;
constexpr float kLandShakeTotal = kLandShakeIn + kLandShakeOut;
constexpr float kLandShakeZm = -0.02f;
constexpr float kLandShakeRollDeg = 0.5f;

constexpr float kMeleeAirTau = 0.045f;

// Blueprints/Weapons/*HitRollEffect (LegacyCameraShake): duration, blend in, blend out, pitch, yaw, roll (deg).
constexpr std::array<HitRollParams, 6> kHitRolls{{
    {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f},
    {0.2f, 0.05f, 0.15f, 4.5f, 0.35f, 5.0f},
    {0.225f, 0.0375f, 0.2625f, 3.25f, 0.225f, 4.0f},
    {0.15f, 0.0375f, 0.2625f, 2.75f, 0.225f, 1.75f},
    {0.175f, 0.025f, 0.15f, 3.0f, 0.35f, 2.0f},
    {0.4f, 0.025f, 0.375f, -3.0f, 0.5f, 12.0f},
}};

float landing_curve_scale(float distance_m)
{
    const float cm = distance_m * 100.0f;
    if (cm <= 25.0f) {
        return 0.0f;
    }
    if (cm < 200.0f) {
        return (cm - 25.0f) / 175.0f;
    }
    if (cm < 400.0f) {
        return 1.0f + (cm - 200.0f) / 200.0f;
    }
    return 2.0f;
}

float hash_signed(std::uint32_t seed, std::uint32_t salt)
{
    std::uint32_t x = seed ^ (salt * 0x9e3779b1u);
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return static_cast<float>(x) / static_cast<float>(0x7fffffffu) - 1.0f;
}

struct CsBone {
    glm::vec3 t{0};
    glm::quat q{1, 0, 0, 0};
};

void compute_cs(const Pose& pose, const Rig& rig, std::vector<CsBone>& cs)
{
    cs.resize(pose.size());
    for (std::size_t i = 0; i < pose.size(); ++i) {
        const int parent = rig.parents[i];
        if (parent < 0) {
            cs[i] = {pose[i].position, pose[i].rotation};
        } else {
            const auto& p = cs[static_cast<std::size_t>(parent)];
            cs[i].t = p.t + p.q * pose[i].position;
            cs[i].q = glm::normalize(p.q * pose[i].rotation);
        }
    }
}

void write_local(Pose& pose, const Rig& rig, const std::vector<CsBone>& cs, int bone)
{
    const auto idx = static_cast<std::size_t>(bone);
    const int parent = rig.parents[idx];
    if (parent < 0) {
        pose[idx].position = cs[idx].t;
        pose[idx].rotation = cs[idx].q;
        return;
    }
    const auto& p = cs[static_cast<std::size_t>(parent)];
    const glm::quat inv_p = glm::conjugate(p.q);
    pose[idx].position = inv_p * (cs[idx].t - p.t);
    pose[idx].rotation = glm::normalize(inv_p * cs[idx].q);
}

void refresh_descendants(const Pose& pose, const Rig& rig, std::vector<CsBone>& cs, int root)
{
    for (std::size_t i = static_cast<std::size_t>(root) + 1; i < pose.size(); ++i) {
        int p = rig.parents[i];
        while (p > root) {
            p = rig.parents[static_cast<std::size_t>(p)];
        }
        if (p != root) {
            continue;
        }
        const auto& parent_cs = cs[static_cast<std::size_t>(rig.parents[i])];
        cs[i].t = parent_cs.t + parent_cs.q * pose[i].position;
        cs[i].q = glm::normalize(parent_cs.q * pose[i].rotation);
    }
}

glm::quat nlerp(glm::quat a, glm::quat b, float w)
{
    if (glm::dot(a, b) < 0.0f) {
        b = -b;
    }
    const glm::quat r = a * (1.0f - w) + b * w;
    const float len2 = glm::dot(r, r);
    return len2 > 1e-12f ? r / std::sqrt(len2) : glm::quat{1, 0, 0, 0};
}

void modify_wgo(Pose& pose, const Rig& rig, std::vector<CsBone>& cs, int wgo,
                const glm::quat* q_delta, const glm::vec3* t_delta, bool local_t, float alpha)
{
    const float w = std::clamp(alpha, 0.0f, 1.0f);
    if (w < 1e-5f) {
        return;
    }
    const auto idx = static_cast<std::size_t>(wgo);
    const CsBone src = cs[idx];
    CsBone dst = src;
    if (q_delta) {
        dst.q = glm::normalize((*q_delta) * src.q);
    }
    if (t_delta) {
        dst.t += local_t ? (src.q * (*t_delta)) : (*t_delta);
    }
    if (w >= 1.0f - 1e-5f) {
        cs[idx] = dst;
    } else {
        cs[idx].t = glm::mix(src.t, dst.t, w);
        cs[idx].q = nlerp(src.q, dst.q, w);
    }
    write_local(pose, rig, cs, wgo);
    refresh_descendants(pose, rig, cs, wgo);
}

glm::quat from_to_quat(glm::vec3 from, glm::vec3 to)
{
    const float d = 1.0f + glm::dot(from, to);
    glm::quat q;
    if (d >= 1e-6f) {
        const glm::vec3 c = glm::cross(from, to);
        q = glm::quat{d, c.x, c.y, c.z};
    } else if (std::abs(from.x) > std::abs(from.y)) {
        q = glm::quat{0.0f, -from.z, 0.0f, from.x};
    } else {
        q = glm::quat{0.0f, 0.0f, -from.z, from.y};
    }
    const float len2 = glm::dot(q, q);
    return len2 > 1e-12f ? q / std::sqrt(len2) : glm::quat{1, 0, 0, 0};
}

glm::vec3 safe_normalize(glm::vec3 v)
{
    const float len = glm::length(v);
    return len > 1e-8f ? v / len : glm::vec3{0};
}

void solve_arm(Pose& pose, const Rig& rig, std::vector<CsBone>& cs, const ArmIkRig::Arm& arm,
               glm::vec3 target_pos, glm::quat target_rot)
{
    const auto s_idx = static_cast<std::size_t>(arm.shoulder);
    const auto e_idx = static_cast<std::size_t>(arm.elbow);
    const auto h_idx = static_cast<std::size_t>(arm.hand);

    const glm::vec3 p_s = cs[s_idx].t;
    const glm::vec3 p_e = cs[e_idx].t;
    const glm::vec3 p_h = cs[h_idx].t;

    const float len1 = glm::length(p_e - p_s);
    const float len2 = glm::length(p_h - p_e);
    const float total_len = len1 + len2;
    const glm::vec3 to_target = target_pos - p_s;
    float dist = glm::length(to_target);
    glm::vec3 dir{1, 0, 0};
    if (dist < 1e-8f) {
        dist = 1e-8f;
    } else {
        dir = to_target / dist;
    }

    const glm::vec3 orig_upper = p_e - p_s;
    glm::vec3 pole{0, 1, 0};
    const glm::vec3 perp_check = glm::cross(dir, orig_upper);
    if (glm::length(orig_upper) >= 1e-8f && glm::length(perp_check) >= 1e-8f) {
        pole = safe_normalize(orig_upper - glm::dot(orig_upper, dir) * dir);
    }

    glm::vec3 new_e;
    glm::vec3 new_h;
    if (dist >= total_len) {
        new_h = p_s + dir * total_len;
        new_e = p_s + dir * len1;
    } else {
        const float denom = 2.0f * len1 * dist;
        const float cos_a = denom != 0.0f ? (len1 * len1 + dist * dist - len2 * len2) / denom : 0.0f;
        const float clamped_cos = std::clamp(cos_a, -1.0f, 1.0f);
        const float sin_a = std::sqrt(std::max(0.0f, 1.0f - clamped_cos * clamped_cos));
        const float h_proj = len1 * sin_a;
        float along = std::sqrt(std::max(0.0f, len1 * len1 - h_proj * h_proj));
        if (cos_a < 0.0f) {
            along = -along;
        }
        new_e = p_s + dir * along + pole * h_proj;
        new_h = target_pos;
    }

    const glm::vec3 u_old = safe_normalize(p_e - p_s);
    const glm::vec3 u_new = safe_normalize(new_e - p_s);
    cs[s_idx].q = glm::normalize(from_to_quat(u_old, u_new) * cs[s_idx].q);

    const glm::vec3 l_old = safe_normalize(p_h - p_e);
    const glm::vec3 l_new = safe_normalize(new_h - new_e);
    cs[e_idx].q = glm::normalize(from_to_quat(l_old, l_new) * cs[e_idx].q);

    cs[e_idx].t = new_e;
    cs[h_idx].t = new_h;
    cs[h_idx].q = target_rot;

    write_local(pose, rig, cs, arm.shoulder);
    write_local(pose, rig, cs, arm.elbow);
    write_local(pose, rig, cs, arm.hand);
    refresh_descendants(pose, rig, cs, arm.shoulder);
}

}

AimLagSpring::AimLagSpring(float stiffness, float damping)
    : k_(stiffness), c_(2.0f * damping * std::sqrt(stiffness))
{
}

void AimLagSpring::reset()
{
    x_ = {};
    v_ = {};
    target_ = {};
    acc_ = 0.0f;
    active_ = false;
}

void AimLagSpring::add_delta(float d_yaw_deg, float d_pitch_deg)
{
    if (d_yaw_deg == 0.0f && d_pitch_deg == 0.0f) {
        return;
    }
    target_[0] += d_yaw_deg * kTargetScale;
    target_[1] += d_pitch_deg * kTargetScale;
    active_ = true;
    for (int i = 0; i < 2; ++i) {
        if (std::abs(target_[i]) > 3600.0f) {
            const float wrap = std::round(target_[i] / 360.0f) * 360.0f;
            target_[i] -= wrap;
            x_[i] -= wrap;
        }
    }
}

void AimLagSpring::rk4(float h)
{
    for (int i = 0; i < 2; ++i) {
        const float t = target_[i];
        const float x = x_[i];
        const float v = v_[i];
        const auto accel = [&](float px, float pv) { return k_ * (t - px) - c_ * pv; };

        const float k1x = v;
        const float k1v = accel(x, v);
        const float k2x = v + 0.5f * h * k1v;
        const float k2v = accel(x + 0.5f * h * k1x, v + 0.5f * h * k1v);
        const float k3x = v + 0.5f * h * k2v;
        const float k3v = accel(x + 0.5f * h * k2x, v + 0.5f * h * k2v);
        const float k4x = v + h * k3v;
        const float k4v = accel(x + h * k3x, v + h * k3v);

        x_[i] = x + (h / 6.0f) * (k1x + 2.0f * k2x + 2.0f * k3x + k4x);
        v_[i] = v + (h / 6.0f) * (k1v + 2.0f * k2v + 2.0f * k3v + k4v);
    }
}

void AimLagSpring::step(float dt)
{
    if (!active_) {
        return;
    }
    acc_ = std::min(acc_ + std::max(0.0f, dt), kSpringMaxAccum);
    int steps = 0;
    while (acc_ >= kSpringStep && steps < kSpringMaxSteps) {
        rk4(kSpringStep);
        acc_ -= kSpringStep;
        ++steps;
    }
    if (acc_ > 0.0f && acc_ < kSpringStep) {
        rk4(acc_);
        acc_ = 0.0f;
    }
    const float dist = std::hypot(x_[0] - target_[0], x_[1] - target_[1]);
    const float spd = std::hypot(v_[0], v_[1]);
    if (dist <= kSpringSnapX && spd <= kSpringSnapV) {
        x_ = target_;
        v_ = {};
        active_ = false;
    }
}

GunMotionTuning gun_motion_tuning(std::string_view weapon, [[maybe_unused]] bool legacy)
{
    struct Entry {
        std::string_view name;
        GunMotionTuning tuning;
    };
    // port: app/site/aim-ads/graph-runtime.mjs (gn primarySpring, secondarySpring,
    // fire.armsMontage blendIn/blendOut, kickDistance, adsPop, adsKickBackDistance with
    // fireZoomed taking over when present) @f74986c, plus VALORANT 13.09 pistol/shotgun
    // PrimaryAimSpring1P / SecondaryAimSpring1P values from Gun + weapon Blueprints.
    static constexpr std::array<Entry, 19> table{{
        {"viewmodel", {600, 0.75f, 220, 0.68f, 0, 0.25f, 1, 0.8f, 0.8f, -5.0f}},
        {"phantom", {600, 0.75f, 220, 0.68f, 0, 0.1f, 0.5f, 0.8f, 0.8f, -2.5f}},
        {"guardian", {600, 0.7f, 775, 0.6f, 0, 0.1f, 3, 0.8f, 0.8f, -7.5f}},
        {"odin", {300, 0.75f, 220, 0.65f, 0.1f, 0.1f, 2, 0.5f, 0.5f, -3.0f}},
        {"ares", {200, 0.95f, 400, 0.65f, 0, 0.2f, 1.2f, 0.5f, 0.5f, -1.25f}},
        {"spectre", {600, 0.8f, 400, 0.68f, 0, 0.1f, 0.8f, 0.8f, 0.8f, -2.75f}},
        {"stinger", {800, 0.75f, 500, 0.7f, 0, 0.05f, 0.9f, 0.8f, 0.8f, -2.0f}},
        {"bulldog", {400, 0.75f, 700, 0.68f, 0, 0.1f, 1, 0.8f, 0.8f, -5.0f}},
        {"marshal", {700, 0.65f, 600, 0.45f, 0, 0.1f, 0, 0.5f, 0.5f, 0.0f}},
        {"outlaw", {700, 0.65f, 600, 0.45f, 0, 0, 0, 0.3f, 0.5f, 0.0f}},
        {"operator", {270, 0.65f, 450, 0.5f, 0, 0.2f, 0, 0.5f, 0.5f, 0.0f}},
        {"classic", {400, 0.75f, 1000, 0.55f}},
        {"ghost", {300, 0.75f, 1050, 0.65f}},
        {"sheriff", {400, 0.7f, 900, 0.65f}},
        {"frenzy", {450, 0.75f, 1100, 0.65f}},
        {"shorty", {300, 0.75f, 975, 0.55f}},
        {"bucky", {500, 0.7f, 700, 0.45f}},
        {"judge", {290, 0.72f, 500, 0.5f}},
        // Ability_Melee_Base Primary/SecondaryAimSpring1P stiffness and dampening.
        {"melee", {500, 0.55f, 250, 0.8f}},
    }};
    if (weapon.find("vandal") != std::string_view::npos) {
        weapon = "viewmodel";
    }
    GunMotionTuning tuning;
    for (const auto& entry : table) {
        if (weapon.find(entry.name) != std::string_view::npos) {
            tuning = entry.tuning;
            break;
        }
    }
    return tuning;
}

float ads_recovery_curve(float fraction)
{
    // graph-runtime.mjs default tuning adsRecoveryCurve, keys [t, value, mode, arrive, leave].
    struct Key {
        float t, v;
        bool cubic;
        float arrive, leave;
    };
    static constexpr std::array<Key, 4> keys{{
        {0.0f, 0.0f, false, 5.261274f, 0.0f},
        {0.05f, 1.0f, false, 0.0017878638f, -0.07294351f},
        {0.06f, 1.0f, true, -0.71645916f, -2.7234092f},
        {1.0f, 0.0f, true, -0.09716769f, -0.09716817f},
    }};
    if (fraction <= keys.front().t) {
        return keys.front().v;
    }
    if (fraction >= keys.back().t) {
        return keys.back().v;
    }
    std::size_t hi = 1;
    while (keys[hi].t <= fraction) {
        ++hi;
    }
    const Key& a = keys[hi - 1];
    const Key& b = keys[hi];
    const float c = b.t - a.t;
    const float l = c > 0.0f ? (fraction - a.t) / c : 0.0f;
    if (!a.cubic) {
        return a.v + (b.v - a.v) * l;
    }
    const float f = a.v + a.leave * c / 3.0f;
    const float d = b.v - b.arrive * c / 3.0f;
    const float h = 1.0f - l;
    return h * h * h * a.v + 3.0f * h * h * l * f + 3.0f * h * l * l * d + l * l * l * b.v;
}

glm::mat4 ads_placement(const GunMotionTuning& tuning, const AdsPlacementInput& in)
{
    const float alpha = std::clamp(in.ads, 0.0f, 1.0f);
    if (alpha <= 1e-5f) {
        return glm::mat4{1};
    }
    // pose(): ao = camRecoil - recoil * follow; the mesh turns by (recoil + pop * ao) - camRecoil,
    // scaled by the zoom FOV ratio. The upstream roll term is zero for spray recoil.
    const float ao_pitch = in.cam_recoil_pitch_deg - in.recoil_pitch_deg * in.follow_pitch;
    const float ao_yaw = in.cam_recoil_yaw_deg - in.recoil_yaw_deg * in.follow_yaw;
    const float pop_pitch = (in.recoil_pitch_deg + tuning.ads_pop_pitch * ao_pitch -
                             in.cam_recoil_pitch_deg) * in.zoom_scale;
    const float pop_yaw = (in.recoil_yaw_deg + tuning.ads_pop_yaw * ao_yaw -
                           in.cam_recoil_yaw_deg) * in.zoom_scale;
    // Pitch up is +X; recoil yaw is positive right, which is -Y in the right-handed view.
    const glm::quat pop = glm::angleAxis(glm::radians(-pop_yaw), glm::vec3{0, 1, 0}) *
        glm::angleAxis(glm::radians(pop_pitch), glm::vec3{1, 0, 0});
    // DXHU7cEs.js: component blend toward the pop, then normalize (nlerp, shorter arc).
    const float sign = pop.w >= 0.0f ? 1.0f : -1.0f;
    const glm::quat blended = glm::normalize(glm::quat{pop.w * alpha + (1.0f - alpha) * sign,
        pop.x * alpha, pop.y * alpha, pop.z * alpha});
    float kick_cm = 0.0f;
    if (in.shot_seconds >= 0.0f && in.cycle_seconds > 0.0f) {
        const float fraction = std::clamp(in.shot_seconds / in.cycle_seconds, 0.0f, 1.0f);
        kick_cm = tuning.ads_kick_cm * ads_recovery_curve(fraction);
    }
    // The pivot is the eye (the view origin), so only the kick moves the gun: alpha * R * kick.
    const glm::vec3 kick{0.0f, 0.0f, -kick_cm / 100.0f};
    glm::mat4 out = glm::mat4_cast(blended);
    out[3] = glm::vec4(alpha * (pop * kick), 1.0f);
    return out;
}

float movement_alpha(float speed_mps, float run_speed_mps, bool crouch, bool walk,
                     float zoom_move_ratio)
{
    const float state = crouch ? 0.35f : walk ? 0.6f : 1.0f;
    const float top = run_speed_mps * state * (zoom_move_ratio > 0.0f ? zoom_move_ratio : 1.0f);
    return top > 1e-5f ? std::clamp(speed_mps / top, 0.0f, 1.0f) : 0.0f;
}

void AimSway::configure(std::string_view weapon)
{
    if (weapon == weapon_) {
        return;
    }
    weapon_ = std::string(weapon);
    const auto tuning = gun_motion_tuning(weapon);
    reference_[0] = AimLagSpring{tuning.primary_stiffness, tuning.primary_damping};
    reference_[1] = AimLagSpring{tuning.secondary_stiffness, tuning.secondary_damping};
    reset();
}

void AimSway::reset()
{
    for (auto& spring : reference_) spring.reset();
    sample_ = reference_;
    frame_delta_ = {};
    step_delta_ = {};
    step_elapsed_ = 0;
}

void AimSway::add_delta(float d_yaw_deg, float d_pitch_deg)
{
    frame_delta_[0] += d_yaw_deg;
    frame_delta_[1] += d_pitch_deg;
}

void AimSway::step(double dt, InputTiming timing)
{
    constexpr double reference_step = 1.0 / 240.0;
    const auto integrate = [&](auto& springs, double elapsed) {
        for (auto& spring : springs) {
            if (timing == InputTiming::after_step) spring.step(static_cast<float>(elapsed));
            spring.add_delta(static_cast<float>(step_delta_[0]), static_cast<float>(step_delta_[1]));
            if (timing == InputTiming::before_step) spring.step(static_cast<float>(elapsed));
        }
    };

    // Resample each mouse interval at the original 240 Hz tuning. Preview the
    // unfinished interval from a copy so rendering it cannot change the spring.
    const double elapsed = std::clamp(dt, 0.0, double(kSpringMaxAccum));
    if (elapsed == 0) step_delta_ = {step_delta_[0] + frame_delta_[0], step_delta_[1] + frame_delta_[1]};
    for (double remaining = elapsed; remaining > 1e-12;) {
        const double until_step = reference_step - step_elapsed_;
        const double slice = std::min(remaining, until_step);
        for (std::size_t axis = 0; axis < step_delta_.size(); ++axis) {
            step_delta_[axis] += frame_delta_[axis] * (slice / elapsed);
        }
        remaining -= slice;
        step_elapsed_ += slice;
        if (reference_step - step_elapsed_ > 1e-12) break;
        integrate(reference_, reference_step);
        step_elapsed_ = 0;
        step_delta_ = {};
    }
    frame_delta_ = {};
    sample_ = reference_;
    if (step_elapsed_ > 0 || step_delta_[0] != 0 || step_delta_[1] != 0) {
        integrate(sample_, step_elapsed_);
    }
}

float AimLagSpring::aim_yaw() const
{
    return std::clamp(-(target_[0] - x_[0]), -89.0f, 89.0f);
}

float AimLagSpring::aim_pitch() const
{
    return std::clamp(-(target_[1] - x_[1]), -89.0f, 89.0f);
}

void LandingCameraShake::reset()
{
    elapsed_ = 0.0f;
    scale_ = 0.0f;
    airborne_peak_y_.reset();
    active_ = false;
}

float LandingCameraShake::fall_distance(float previous_y, bool was_grounded,
                                        float current_y, bool grounded)
{
    const float peak = std::max(airborne_peak_y_.value_or(previous_y), previous_y);
    if (!grounded) {
        airborne_peak_y_ = std::max(peak, current_y);
        return 0.0f;
    }
    airborne_peak_y_.reset();
    return was_grounded ? 0.0f : std::max(0.0f, peak - current_y);
}

void LandingCameraShake::trigger(float fall_distance_m)
{
    const float s = landing_curve_scale(fall_distance_m);
    if (s > 0.0f) {
        elapsed_ = 0.0f;
        scale_ = s;
        active_ = true;
    }
}

void LandingCameraShake::advance(float dt)
{
    if (!active_) {
        return;
    }
    elapsed_ += std::max(0.0f, dt);
    if (elapsed_ >= kLandShakeTotal) {
        active_ = false;
    }
}

LandingCameraShake::Sample LandingCameraShake::sample() const
{
    if (!active_) {
        return {};
    }
    const float env = elapsed_ < kLandShakeIn
        ? elapsed_ / kLandShakeIn
        : std::max(0.0f, 1.0f - (elapsed_ - kLandShakeIn) / kLandShakeOut);
    constexpr float deg_to_rad = std::numbers::pi_v<float> / 180.0f;
    return {kLandShakeZm * env * scale_, kLandShakeRollDeg * deg_to_rad * env * scale_};
}

const HitRollParams& hit_roll_params(HitRollKind kind)
{
    return kHitRolls[static_cast<std::size_t>(kind)];
}

HitRollKind hit_roll_kind(std::string_view weapon, bool headshot)
{
    // DmgType_*::OnHitHeadshotCameraMod, inheritance resolved per weapon. BasePawn.ShouldAimPunch returns a
    // Shotgun, Pistol or Rifle result as is, and otherwise the machine gun roll for Odin only (Ares moving target
    // hits are filtered out), so an Odin hit that is not a headshot still rolls.
    if (!headshot) {
        return weapon == "odin" ? HitRollKind::machine_gun : HitRollKind::none;
    }
    for (const auto id : {"vandal", "phantom", "bulldog", "warden", "guardian", "sheriff", "operator", "marshal",
                          "outlaw", "headhunter", "tourdeforce", "ares", "odin"}) {
        if (weapon == id) {
            return HitRollKind::rifle;
        }
    }
    for (const auto id : {"classic", "ghost", "frenzy", "spectre", "stinger"}) {
        if (weapon == id) {
            return HitRollKind::pistol;
        }
    }
    for (const auto id : {"bucky", "judge", "shorty"}) {
        if (weapon == id) {
            return HitRollKind::shotgun;
        }
    }
    return HitRollKind::none;
}

void HitRollShake::reset()
{
    hit_ = {};
    land_ = {};
    since_hit_roll_ = kMinSecondsBetweenHitRolls;
    land_tagged_consumed_ = false;
}

void HitRollShake::start(Slot& slot, HitRollKind kind, float scale, float phase)
{
    slot = {kind, 0.0f, scale, phase, true};
}

bool HitRollShake::on_hit(std::string_view weapon, bool headshot, float phase)
{
    const auto kind = hit_roll_kind(weapon, headshot);
    if (kind == HitRollKind::none || since_hit_roll_ < kMinSecondsBetweenHitRolls) {
        return false;
    }
    since_hit_roll_ = 0.0f;
    start(hit_, kind, 1.0f, phase);
    return true;
}

bool HitRollShake::on_land_tagged(float fall_distance_m, float phase)
{
    if (land_tagged_consumed_) {
        return false;
    }
    const float s = landing_curve_scale(fall_distance_m);
    if (!(s > 0.0f)) {
        return false;
    }
    start(land_, HitRollKind::land_tagged, s, phase);
    land_tagged_consumed_ = true;
    return true;
}

void HitRollShake::on_tag_hit()
{
    land_tagged_consumed_ = false;
}

void HitRollShake::note_tag(bool active)
{
    if (!active) {
        land_tagged_consumed_ = false;
    }
}

void HitRollShake::step(Slot& slot, float dt)
{
    if (!slot.active) {
        return;
    }
    slot.elapsed += dt;
    if (slot.elapsed >= hit_roll_params(slot.kind).duration) {
        slot = {};
    }
}

void HitRollShake::advance(float dt)
{
    dt = std::max(0.0f, dt);
    since_hit_roll_ += dt;
    step(hit_, dt);
    step(land_, dt);
}

void HitRollShake::add(const Slot& slot, Sample& out)
{
    if (!slot.active) {
        return;
    }
    const auto& p = hit_roll_params(slot.kind);
    // Blend in and out multiply; a blend out longer than the duration starts fading at once.
    const float in = p.blend_in > 0.0f ? std::clamp(slot.elapsed / p.blend_in, 0.0f, 1.0f) : 1.0f;
    const float out_w = p.blend_out > 0.0f ? std::clamp((p.duration - slot.elapsed) / p.blend_out, 0.0f, 1.0f) : 1.0f;
    const float w = in * out_w * slot.scale;
    constexpr float deg_to_rad = std::numbers::pi_v<float> / 180.0f;
    out.pitch_rad += p.pitch_deg * deg_to_rad * w;
    out.yaw_rad += p.yaw_deg * deg_to_rad * w;
    // The roll oscillator starts at a random offset; AimVal keeps its amplitude and randomises the sign per hit.
    out.roll_rad += p.roll_deg * deg_to_rad * w * (slot.phase < 0.5f ? 1.0f : -1.0f);
}

HitRollShake::Sample HitRollShake::sample() const
{
    Sample out;
    add(hit_, out);
    add(land_, out);
    return out;
}

float HitRollShake::next_phase()
{
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return static_cast<float>(rng_ >> 8) / 16777216.0f;
}

void MeleeAirborneState::reset()
{
    lift_ = 0.0f;
    pitch_ = 0.0f;
}

void MeleeAirborneState::update(float dt, bool grounded, float vertical_velocity_mps)
{
    if (dt < 0.0f || dt > 0.5f) {
        reset();
        return;
    }
    const float v = (!grounded && std::isfinite(vertical_velocity_mps))
        ? std::clamp(vertical_velocity_mps / 5.0f, -1.0f, 1.0f)
        : 0.0f;
    const float w = (dt > 0.0f) ? (1.0f - std::exp(-dt / kMeleeAirTau)) : 0.0f;
    lift_ += (-0.024f * v - lift_) * w;
    pitch_ += (-0.045f * v - pitch_) * w;
}

glm::quat ue_rotator_to_rig_quat(float pitch_deg, float yaw_deg, float roll_deg)
{
    const float half = std::numbers::pi_v<float> / 360.0f;
    const float sp = std::sin(pitch_deg * half);
    const float cp = std::cos(pitch_deg * half);
    const float sy = std::sin(yaw_deg * half);
    const float cy = std::cos(yaw_deg * half);
    const float sr = std::sin(roll_deg * half);
    const float cr = std::cos(roll_deg * half);

    const float qx = cr * sp * sy - sr * cp * cy;
    const float qy = -cr * sp * cy - sr * cp * sy;
    const float qz = cr * cp * sy - sr * sp * cy;
    const float qw = cr * cp * cy + sr * sp * sy;
    // Ct(pitch, yaw, roll) -> [qx, -qy, qz, -qw] in xyzw -> glm::quat(w, x, y, z).
    return glm::normalize(glm::quat{-qw, qx, -qy, qz});
}

ProceduralOffset procedural_lean(float forward_speed_mps, float right_speed_mps,
                               bool left_handed, bool zoomable)
{
    constexpr float vel_scale = 0.005f;
    const float fwd = forward_speed_mps * 100.0f * vel_scale;
    const float right = right_speed_mps * 100.0f * vel_scale;
    const float mirror = left_handed ? -1.0f : 1.0f;
    const float lat = right * mirror * -0.6f;
    return {
        {0.0f, -lat, fwd * -0.1f},
        fwd * -0.1f,
        0.0f,
        right * (right >= 0.0f ? 1.6f : 2.0f) * mirror,
        zoomable ? 1.0f : 0.67f,
    };
}

float procedural_bob_curve(float speed_fraction)
{
    if (speed_fraction <= 0.2f) {
        return 0.0f;
    }
    if (speed_fraction >= 1.0f) {
        return 1.0f;
    }
    // Curve_FP_ProcedulraBobAlpha: cubic key (0.2, 0, leave=0) -> (1.0, 1, arrive=1.495556).
    const float span = 0.8f;
    const float l = (speed_fraction - 0.2f) / span;
    const float h = 1.0f - l;
    const float d = 1.0f - 1.495556f * span / 3.0f;
    return std::clamp(3.0f * h * l * l * d + l * l * l, 0.0f, 1.0f);
}

ProceduralOffset procedural_lower(float speed_mps, float run_speed_mps, bool zoomable, float ads)
{
    const float frac = run_speed_mps > 1e-5f ? std::clamp(speed_mps / run_speed_mps, 0.0f, 1.0f) : 0.0f;
    const float curve = procedural_bob_curve(frac);
    const float base_alpha = zoomable ? 1.0f : 0.8f;
    const float ads_atten = std::clamp(1.0f - ads, 0.0f, 1.0f);
    return {
        {-5.0f, 0.0f, -1.25f},
        0.5f,
        0.0f,
        0.0f,
        std::clamp(curve * base_alpha * ads_atten, 0.0f, 1.0f),
    };
}

ProceduralOffset procedural_idle_breathing(float seconds, float blend)
{
    const float weight = std::clamp(blend, 0.0f, 1.0f);
    if (weight <= 1e-5f || !std::isfinite(seconds) || seconds <= 0.0f) {
        return {};
    }
    // 3.6 s breathing cycle (and 7.2 s lateral sway); starts at 0 so t=0 tests stay invariant.
    constexpr float cycle_seconds = 3.6f;
    const float phase = std::numbers::pi_v<float> * 2.0f * seconds / cycle_seconds;
    const float vertical = std::sin(phase);
    const float lateral = std::sin(0.5f * phase);
    return {
        {0.0012f * lateral * weight, 0.0022f * vertical * weight, 0.0008f * vertical * weight},
        0.20f * vertical * weight,
        0.12f * lateral * weight,
        0.18f * lateral * weight,
        weight,
    };
}

RecoilKickResult procedural_recoil_kick(float fire_seconds, float recoil_pitch_deg,
                                        float recoil_yaw_deg, float firing_error_deg,
                                        std::int64_t fire_tick, bool left_handed,
                                        float kick_distance)
{
    RecoilKickResult out;
    if (fire_seconds < 0.0f || fire_seconds >= 0.25f) {
        return out;
    }
    const float punch = std::clamp(fire_seconds / 0.25f, 0.0f, 1.0f);
    const float kick = std::clamp(1.0f - punch * punch, 0.0f, 1.0f);
    const float mirror = left_handed ? -1.0f : 1.0f;
    out.kick_alpha = kick;
    out.loco_scale = 1.0f - 0.6f * kick;
    out.kick_back_cm = -4.0f * kick_distance;
    out.pitch_deg = recoil_pitch_deg * 0.28f;
    out.yaw_deg = recoil_yaw_deg * mirror * 0.6f;

    if (fire_tick >= 0) {
        const float noise_err = std::min(0.5f, std::clamp(firing_error_deg / 15.0f, 0.0f, 1.0f));
        const auto seed = static_cast<std::uint32_t>(fire_tick) * 0x9e3779b1u ^ 0x5f3759dfu;
        out.noise_alpha = kick;
        out.noise_translation_rig = {
            hash_signed(seed, 1) * 0.2f,
            -hash_signed(seed, 2) * 0.2f,
            hash_signed(seed, 3) * 1.0f,
        };
        out.noise_roll_deg = hash_signed(seed, 4) * 0.5f;
        out.noise_pitch_deg = hash_signed(seed, 5) * recoil_pitch_deg * 0.24f * noise_err;
        out.noise_yaw_deg = hash_signed(seed, 6) * recoil_yaw_deg * 2.4f * noise_err;
    }
    return out;
}

float fallback_fire_envelope(float elapsed, float burst_span, float last_interval)
{
    // DXHU7cEs.js:22,114 @91eb5be (Ie and bu).
    if (elapsed < 0.f) {
        return 0.f;
    }
    constexpr float rise = .02f;
    constexpr float settle = .25f;
    const float since_first = elapsed + burst_span;
    if (since_first < rise) {
        return since_first / rise;
    }
    const float hold = std::max(last_interval, rise - burst_span);
    const float remaining = std::clamp(1.f - (elapsed - hold) / settle, 0.f, 1.f);
    return remaining * remaining;
}

glm::mat4 fallback_rig_motion(const glm::vec3& movement_pivot, const glm::vec3& punch_pivot,
    const ProceduralOffset& lean, const ProceduralOffset& lower, float hip_weight,
    float fire_envelope, unsigned burst_index)
{
    // DXHU7cEs.js:22,40,169-177 @91eb5be (Xt, aP, procedural and punch groups).
    const auto movement_rotation = [hip_weight](const ProceduralOffset& offset) {
        const glm::vec3 angles = glm::radians(glm::vec3{offset.roll_deg, -offset.pitch_deg, -offset.yaw_deg});
        return glm::slerp(glm::quat{1, 0, 0, 0}, glm::quat{angles}, offset.alpha * hip_weight);
    };
    const auto around = [](const glm::vec3& pivot, const glm::quat& rotation, const glm::vec3& shift) {
        auto transform = glm::mat4_cast(rotation);
        transform[3] = glm::vec4(pivot - rotation * pivot + shift, 1.f);
        return transform;
    };
    const glm::quat motion = movement_rotation(lower) * movement_rotation(lean);
    const glm::vec3 shift = (lean.translation_rig * lean.alpha + lower.translation_rig * lower.alpha) * hip_weight;

    const float time = std::min(1.f, static_cast<float>(burst_index) / 24.f);
    constexpr float middle_t = .70518386f;
    constexpr float middle_value = .81287855f;
    const bool first = time < middle_t;
    const float span = first ? middle_t : 1.f - middle_t;
    const float t = (time - (first ? 0.f : middle_t)) / span;
    const float h = 1.f - t;
    const float v0 = first ? 0.f : middle_value;
    const float v1 = first ? middle_value : 1.f;
    const float leave = first ? .09317862f : 1.952853f;
    const float arrive = first ? 1.9528542f : 0.f;
    const float curve = h * h * (1.f + 2.f * t) * v0 + t * t * (3.f - 2.f * t) * v1
        + t * h * span * (h * leave - t * arrive);
    const float punch = fire_envelope * curve;
    const auto pitch = glm::angleAxis(glm::radians(-1.15f * punch), glm::vec3{0, 1, 0});
    return around(movement_pivot, motion, shift) * around(punch_pivot, pitch, {-5.f * punch, 0.f, 0.f});
}

bool ArmIkRig::valid() const
{
    if (wgo < 0) {
        return false;
    }
    for (const auto& arm : arms) {
        if (arm.shoulder < 0 || arm.elbow < 0 || arm.hand < 0 || arm.target < 0) {
            return false;
        }
    }
    return true;
}

ArmIkRig find_arm_ik_rig(const Rig& rig)
{
    ArmIkRig ik;
    ik.wgo = rig.index("WeaponGameOverride");
    ik.arms[0] = {rig.index("L_Shoulder"), rig.index("L_Elbow"), rig.index("L_Hand"),
                  rig.index("L_Weapon_HandOffset")};
    ik.arms[1] = {rig.index("R_Shoulder"), rig.index("R_Elbow"), rig.index("R_Hand"),
                  rig.index("R_Weapon_HandTarget")};
    return ik;
}

WristGrip sample_wrist_grip(const Pose& pose, const Rig& rig, const ArmIkRig& ik, int weapon_bone)
{
    std::vector<CsBone> cs;
    compute_cs(pose, rig, cs);
    WristGrip grip{weapon_bone, {}};
    const auto& weapon = cs[static_cast<std::size_t>(weapon_bone)];
    const auto inverse_rotation = glm::conjugate(weapon.q);
    for (std::size_t i = 0; i < ik.arms.size(); ++i) {
        const auto& wrist = cs[static_cast<std::size_t>(ik.arms[i].hand)];
        grip.wrists[i] = {inverse_rotation * (wrist.t - weapon.t), inverse_rotation * wrist.q};
    }
    return grip;
}

void apply_wgo_procedural(Pose& pose, const Rig& rig, const ArmIkRig& ik,
                          const ProceduralOffset& lean, const ProceduralOffset& lower,
                          const RecoilKickResult& recoil, float ads, const WristGrip* grip)
{
    // At full ADS, solve the wrists without moving the weapon.
    const float wgo_blend = ads >= 1.0f - 1e-5f ? 0.f : 1.f - std::clamp(ads, 0.f, 1.f);
    if (!ik.valid() || (!grip && wgo_blend == 0.f)) {
        return;
    }
    std::vector<CsBone> cs;
    compute_cs(pose, rig, cs);

    std::array<CsBone, 2> before_hand;
    std::array<CsBone, 2> before_target;
    if (!grip) {
        for (std::size_t i = 0; i < ik.arms.size(); ++i) {
            before_hand[i] = cs[static_cast<std::size_t>(ik.arms[i].hand)];
            before_target[i] = cs[static_cast<std::size_t>(ik.arms[i].target)];
        }
    }

    if (recoil.kick_alpha > 1e-5f) {
        const glm::quat q = ue_rotator_to_rig_quat(recoil.pitch_deg, recoil.yaw_deg, 0.0f);
        modify_wgo(pose, rig, cs, ik.wgo, &q, nullptr, false, recoil.kick_alpha * wgo_blend);
        const glm::vec3 t{recoil.kick_back_cm, 0.0f, 0.0f};
        modify_wgo(pose, rig, cs, ik.wgo, nullptr, &t, false, recoil.kick_alpha * wgo_blend);
    }
    if (recoil.noise_alpha > 1e-5f) {
        const glm::quat q = ue_rotator_to_rig_quat(recoil.noise_pitch_deg, recoil.noise_yaw_deg,
                                                   recoil.noise_roll_deg);
        modify_wgo(pose, rig, cs, ik.wgo, &q, &recoil.noise_translation_rig, true,
                   recoil.noise_alpha * wgo_blend);
    }
    if (lean.alpha > 1e-5f) {
        const glm::quat q = ue_rotator_to_rig_quat(lean.pitch_deg, lean.yaw_deg, lean.roll_deg);
        modify_wgo(pose, rig, cs, ik.wgo, &q, &lean.translation_rig, false, lean.alpha * wgo_blend);
    }
    if (lower.alpha > 1e-5f) {
        const glm::quat q = ue_rotator_to_rig_quat(lower.pitch_deg, lower.yaw_deg, lower.roll_deg);
        modify_wgo(pose, rig, cs, ik.wgo, &q, &lower.translation_rig, false,
                   lower.alpha * wgo_blend);
    }

    for (std::size_t i = 0; i < 2; ++i) {
        const auto& arm = ik.arms[i];
        glm::vec3 target_pos;
        glm::quat target_rot;
        if (grip) {
            const auto& socket = cs[static_cast<std::size_t>(grip->weapon_bone)];
            target_pos = socket.t + socket.q * grip->wrists[i].position;
            target_rot = glm::normalize(socket.q * grip->wrists[i].rotation);
        } else {
            const auto& target = cs[static_cast<std::size_t>(arm.target)];
            const auto dq = glm::normalize(target.q * glm::conjugate(before_target[i].q));
            target_pos = target.t + dq * (before_hand[i].t - before_target[i].t);
            target_rot = glm::normalize(dq * before_hand[i].q);
        }
        const CsBone& cur_hand = cs[static_cast<std::size_t>(arm.hand)];
        if (glm::length(target_pos - cur_hand.t) > 1e-6f ||
            std::abs(std::abs(glm::dot(target_rot, cur_hand.q)) - 1.0f) > 1e-7f) {
            solve_arm(pose, rig, cs, arm, target_pos, target_rot);
        }
    }
}

}
