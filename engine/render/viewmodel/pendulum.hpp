#pragma once

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <tuple>

namespace av::vm {

struct PendulumBody {
    glm::vec2 limits{}; // Swing about X, then twist about Y.
    float damping{};
    float center{}; // Distance along local -Z in metres.
    glm::mat3 inertia{1}; // About the pivot, divided by total mass, in square metres.
};

struct PendulumMount {
    glm::dvec3 position{};
    glm::quat rotation{1, 0, 0, 0};
};

struct PendulumState {
    glm::vec2 angles{};
    glm::vec3 momentum{}; // World angular momentum divided by total mass.
    PendulumMount previous{};
    glm::dvec3 pivot_velocity{};
    glm::vec3 pivot_acceleration{};
    double acceleration_time{-1};
    double time{-1};
    double previous_dt{};
    double remainder{};
};

inline glm::quat pendulum_rotation(glm::vec2 angles)
{
    return glm::angleAxis(angles.y, glm::vec3{0, 1, 0}) *
           glm::angleAxis(angles.x, glm::vec3{1, 0, 0});
}

inline glm::vec2 pendulum_rest(const PendulumBody& body, glm::quat mount, glm::vec3 gravity)
{
    const auto down = glm::inverse(mount) * gravity;
    if (glm::dot(down, down) == 0) return {};
    const float twist = std::clamp(std::atan2(-down.x, -down.z), -body.limits.y, body.limits.y);
    const float along = -down.x * std::sin(twist) - down.z * std::cos(twist);
    const float swing = std::clamp(std::atan2(down.y, along), -body.limits.x, body.limits.x);
    return {swing, twist};
}

inline glm::vec2 step_pendulum(PendulumState& state, const PendulumBody& body,
                               PendulumMount mount, double time, glm::vec3 gravity,
                               bool reset = false)
{
    constexpr double step = 1.0 / 600;
    const double dt = time - state.time;
    const auto displacement = mount.position - state.previous.position;
    const auto finite = [](auto vector) {
        return std::isfinite(vector.x) && std::isfinite(vector.y) && std::isfinite(vector.z);
    };
    if (!std::isfinite(time) || !finite(mount.position) || !finite(gravity) ||
        !std::isfinite(glm::dot(mount.rotation, mount.rotation))) {
        state = {};
        return {};
    }
    if (reset || state.time < 0 || dt < 0 || dt > .25) {
        state = {};
        state.angles = pendulum_rest(body, mount.rotation, gravity);
        state.previous = mount;
        state.time = time;
        return state.angles;
    }
    if (dt == 0) return state.angles;

    // The velocity samples are centered in their respective frame intervals.
    const auto velocity = displacement / dt;
    const auto acceleration = state.previous_dt > 0
        ? glm::vec3((velocity - state.pivot_velocity) * (2 / (dt + state.previous_dt)))
        : glm::vec3{};
    const double acceleration_time = state.time + (dt - state.previous_dt) / 4;
    const auto jerk = state.acceleration_time >= 0
        ? (acceleration - state.pivot_acceleration) /
            static_cast<float>(acceleration_time - state.acceleration_time)
        : glm::vec3{};
    const auto endpoint = glm::dot(mount.rotation, state.previous.rotation) < 0
        ? -mount.rotation : mount.rotation;
    const auto delta = endpoint * glm::conjugate(state.previous.rotation);
    const auto axis = glm::vec3{delta.x, delta.y, delta.z};
    const float sine = glm::length(axis);
    const auto mount_speed = sine > 0
        ? axis * (2.f * std::atan2(sine, delta.w) / (sine * static_cast<float>(dt)))
        : glm::vec3{};
    const float damping = std::exp(-body.damping * static_cast<float>(step));
    const auto kinetics = [&](glm::quat parent, glm::vec2 angles) {
        const auto twist = glm::angleAxis(angles.y, glm::vec3{0, 1, 0});
        const auto rotation = parent * pendulum_rotation(angles);
        const auto axes = glm::mat2x3{parent * (twist * glm::vec3{1, 0, 0}), parent * glm::vec3{0, 1, 0}};
        const auto basis = glm::mat3_cast(rotation);
        const auto inertia = basis * body.inertia * glm::transpose(basis);
        return std::tuple{axes, inertia, rotation * glm::vec3{0, 0, -body.center}};
    };

    // Keep momentum in world space so a rotating mount does not drag the body along.
    double sample = step - state.remainder;
    for (; sample <= dt + 1e-9; sample += step) {
        const auto parent = glm::normalize(glm::slerp(state.previous.rotation, endpoint,
            static_cast<float>(std::clamp(sample / dt, 0.0, 1.0))));
        const auto [axes, inertia, center] = kinetics(parent, state.angles);
        // Advance the centered acceleration estimate to the midpoint of this substep.
        const auto pivot_acceleration = acceleration + jerk * static_cast<float>(
            state.time + sample - step / 2 - acceleration_time);
        state.momentum += glm::cross(center, gravity - pivot_acceleration) * static_cast<float>(step);
        const auto transpose = glm::transpose(axes);
        auto speed = glm::inverse(transpose * inertia * axes) *
            (transpose * (state.momentum - inertia * mount_speed)) * damping;
        for (int axis_index = 0; axis_index < 2; ++axis_index) {
            auto& angle = state.angles[axis_index];
            auto& rate = speed[axis_index];
            const auto limit = body.limits[axis_index];
            angle = std::clamp(angle + rate * static_cast<float>(step), -limit, limit);
            if ((angle >= limit && rate > 0) || (angle <= -limit && rate < 0)) rate = 0;
        }
        const auto [next_axes, next_inertia, next_center] = kinetics(parent, state.angles);
        state.momentum = next_inertia * (mount_speed + next_axes * speed);
    }
    state.remainder = std::max(0.0, dt - (sample - step));
    state.previous = mount;
    state.pivot_velocity = velocity;
    state.pivot_acceleration = acceleration;
    state.acceleration_time = state.previous_dt > 0 ? acceleration_time : -1;
    state.previous_dt = dt;
    state.time = time;
    return state.angles;
}

} // namespace av::vm
