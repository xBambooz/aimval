#pragma once

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace av::vm {

// shortcut: AIMVAL's gun buddy damping is tuning, not a source value; replace it when effective AnimDynamics damping is available.
inline constexpr float accessory_buddy_damping = 10.f;
// shortcut: standard gravity is AIMVAL tuning; replace it if the source project gravity is available.
inline constexpr float accessory_gravity_cm = 980.f;

struct AccessoryLifecycle {
    glm::vec3 eye{0};
    float equip{-1}, round{-1};
    bool spawn_protected{}, left_handed{}, active{};

    bool begin(glm::vec3 next_eye, float next_equip, float next_round, bool next_spawn, bool next_left)
    {
        constexpr float camera_cut_metres = 1.5f;
        const bool reset = !active || next_equip < equip || next_round < round ||
            (next_spawn && !spawn_protected) || next_left != left_handed ||
            glm::distance(eye, next_eye) > camera_cut_metres;
        *this = {next_eye, next_equip, next_round, next_spawn, next_left, true};
        return reset;
    }
};

struct AccessoryBody {
    glm::vec3 center{0};
    glm::mat3 inverse_inertia{0};
    glm::vec3 linear_min{0}, linear_max{0};
    glm::vec3 angular_min{0}, angular_max{0};
    glm::vec3 angular_target{0};
    float linear_damping{accessory_buddy_damping}, angular_damping{accessory_buddy_damping};
    float linear_spring{}, angular_spring{}, gravity_scale{1};
    bool cone{};
};

struct AccessoryBodyPose {
    glm::vec3 translation{0}, angles{0};
};

struct AccessoryBodyState {
    AccessoryBodyPose pose, velocity;
    glm::vec3 mount{0}, sampled_mount{0}, mount_velocity{0}, mount_angular_speed{0};
    glm::quat rotation{1, 0, 0, 0}, sampled_rotation{1, 0, 0, 0};
    double time{-1}, sample_time{-1};
    bool moving{};
};

inline glm::vec3 accessory_angular_displacement(glm::quat change)
{
    if (change.w < 0) change = -change;
    const glm::vec3 toward{change.x, change.y, change.z};
    const auto radius = glm::length(toward);
    return radius > 1e-6f ? toward * (2.f * std::atan2(radius, change.w) / radius) : glm::vec3{0};
}

inline void constrain_accessory_axis(glm::vec3& value, glm::vec3& velocity,
                                    glm::vec3 low, glm::vec3 high)
{
    for (int i = 0; i < 3; ++i) {
        if (value[i] <= low[i] && velocity[i] < 0) velocity[i] = 0;
        if (value[i] >= high[i] && velocity[i] > 0) velocity[i] = 0;
    }
    value = glm::clamp(value, low, high);
}

inline AccessoryBodyPose step_accessory_body(AccessoryBodyState& state, const AccessoryBody& spec,
    glm::vec3 mount, glm::quat rotation, double seconds, bool reset)
{
    constexpr double sample_step = 1.0 / 60;
    constexpr float step = 1.f / 240;
    const auto elapsed = seconds - state.time;
    if (reset || state.time < 0 || elapsed < 0 || elapsed > .25) {
        state = {};
        state.mount = state.sampled_mount = mount;
        state.rotation = state.sampled_rotation = rotation;
        state.time = state.sample_time = seconds;
        state.pose.translation = glm::clamp(glm::vec3{0}, spec.linear_min, spec.linear_max);
        state.pose.angles = glm::clamp(glm::vec3{0}, spec.angular_min, spec.angular_max);
        return state.pose;
    }
    if (elapsed == 0) return state.pose;
    const auto linear_decay = std::exp(-spec.linear_damping * step);
    const auto angular_decay = std::exp(-spec.angular_damping * step);
    // Sample mount motion on its own clock so a 240 FPS client does not amplify camera acceleration.
    for (double next = state.sample_time + sample_step; next <= seconds + 1e-7; next += sample_step) {
        const auto weight = static_cast<float>(std::clamp((next - state.time) / elapsed, 0., 1.));
        const auto sampled_mount = glm::mix(state.mount, mount, weight);
        const auto sampled_rotation = glm::normalize(glm::slerp(state.rotation, rotation, weight));
        const auto basis = glm::conjugate(sampled_rotation);
        const auto velocity = (sampled_mount - state.sampled_mount) / static_cast<float>(sample_step);
        const auto speed = accessory_angular_displacement(sampled_rotation *
            glm::conjugate(state.sampled_rotation)) / static_cast<float>(sample_step);
        const auto acceleration = state.moving ? (velocity - state.mount_velocity) /
            static_cast<float>(sample_step) : glm::vec3{0};
        const auto angular_accel = state.moving ? (speed - state.mount_angular_speed) /
            static_cast<float>(sample_step) : glm::vec3{0};
        const glm::vec3 gravity{0, -accessory_gravity_cm * spec.gravity_scale, 0};
        const auto force = basis * (gravity - acceleration);
        for (int substep = 0; substep < 4; ++substep) {
            const auto arm = glm::quat(state.pose.angles) * spec.center;
            const auto torque = spec.inverse_inertia * glm::cross(arm, force) - basis * angular_accel;
            state.velocity.translation = (state.velocity.translation +
                (force - spec.linear_spring * state.pose.translation) * step) * linear_decay;
            state.velocity.angles = (state.velocity.angles +
                (torque + spec.angular_spring * (spec.angular_target - state.pose.angles)) * step) * angular_decay;
            state.pose.translation += state.velocity.translation * step;
            state.pose.angles += state.velocity.angles * step;
            constrain_accessory_axis(state.pose.translation, state.velocity.translation, spec.linear_min, spec.linear_max);
            constrain_accessory_axis(state.pose.angles, state.velocity.angles, spec.angular_min, spec.angular_max);
            if (spec.cone) {
                const glm::vec2 swing{state.pose.angles.y / spec.angular_max.y, state.pose.angles.z / spec.angular_max.z};
                const auto length = glm::length(swing);
                if (length > 1.f) {
                    state.pose.angles.y /= length;
                    state.pose.angles.z /= length;
                    state.velocity.angles.y = state.velocity.angles.z = 0;
                }
            }
        }
        state.sampled_mount = sampled_mount;
        state.sampled_rotation = sampled_rotation;
        state.mount_velocity = velocity;
        state.mount_angular_speed = speed;
        state.sample_time = next;
        state.moving = true;
    }
    state.mount = mount;
    state.rotation = rotation;
    state.time = seconds;
    return state.pose;
}

} // namespace av::vm
