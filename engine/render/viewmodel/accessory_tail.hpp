#pragma once

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <span>

namespace av::vm {

struct AccessoryTailSpec {
    float length;
    float damping;
    float stiffness;
    float angle;
    float radius;
    double step;
    glm::vec3 gravity;
};

struct AccessoryPlane {
    glm::vec3 point;
    glm::vec3 normal;
};

struct AccessoryTailState {
    glm::vec3 tail{}, previous_tail{}, anchor{}, forward{};
    double time{-1}, sample_time{-1};
};

inline glm::quat accessory_rotation(glm::vec3 from, glm::vec3 to)
{
    const auto scalar = 1.f + glm::dot(from, to);
    if (scalar < 1e-6f) {
        const auto axis = std::abs(from.x) < .9f ? glm::vec3{1, 0, 0} : glm::vec3{0, 1, 0};
        return {0.f, glm::normalize(glm::cross(from, axis))};
    }
    return glm::normalize(glm::quat{scalar, glm::cross(from, to)});
}

inline glm::vec3 constrain_accessory_tail(const AccessoryTailSpec& spec, glm::vec3 tail,
    glm::vec3 anchor, glm::vec3 forward, glm::vec3 normal, std::span<const AccessoryPlane> contacts)
{
    auto direction = tail - anchor;
    direction -= normal * glm::dot(direction, normal);
    direction = glm::dot(direction, direction) < 1e-12f ? forward : glm::normalize(direction);
    // Restore length while projecting contact and cone limits onto the fixed-radius tail sphere.
    for (int pass = 0; pass < 4; ++pass) {
        if (spec.angle > 0) {
            const auto turn = accessory_rotation(forward, direction);
            const auto angle = glm::angle(turn);
            if (angle > spec.angle)
                direction = glm::slerp(glm::quat{1, 0, 0, 0}, turn, spec.angle / angle) * forward;
        }
        bool corrected = false;
        for (const auto& plane : contacts) {
            auto tangent = plane.normal - normal * glm::dot(plane.normal, normal);
            const auto factor = glm::length(tangent);
            if (factor < 1e-6f) continue;
            tangent /= factor;
            const auto minimum = std::clamp(
                (spec.radius - glm::dot(anchor - plane.point, plane.normal)) / (spec.length * factor), -1.f, 1.f);
            const auto dot = glm::dot(direction, tangent);
            if (dot >= minimum - 1e-6f) continue;
            const auto side = direction - dot * tangent;
            direction = tangent * minimum + (glm::dot(side, side) > 1e-12f
                ? glm::normalize(side) * std::sqrt(std::max(0.f, 1.f - minimum * minimum))
                : glm::vec3{0});
            if (glm::dot(direction, direction) < 1e-12f) direction = tangent;
            else direction = glm::normalize(direction);
            corrected = true;
        }
        if (!corrected) break;
    }
    return direction;
}

inline glm::vec3 step_accessory_tail(AccessoryTailState& state,
    const AccessoryTailSpec& spec, glm::vec3 anchor, glm::vec3 forward,
    double time, glm::vec3 frame_translation, glm::quat frame_rotation,
    glm::vec3 planar_normal, std::span<const AccessoryPlane> contacts)
{
    const auto dt = time - state.time;
    if (state.time < 0 || dt < 0 || dt > .25) {
        const auto tip = anchor + forward * spec.length;
        state = {tip, tip, anchor, forward, time, time};
    }
    if (dt > 0 && state.time != time) {
        const auto movement = frame_translation * static_cast<float>(spec.step / dt);
        const auto rotation = glm::slerp(glm::quat{1, 0, 0, 0}, frame_rotation,
                                       static_cast<float>(spec.step / dt));
        for (double next = state.sample_time + spec.step; next <= time + 1e-7; next += spec.step) {
            const auto fraction = static_cast<float>(std::clamp((next - state.time) / dt, 0., 1.));
            const auto origin = glm::mix(state.anchor, anchor, fraction);
            const auto turn = accessory_rotation(state.forward, forward);
            const auto heading = glm::slerp(glm::quat{1, 0, 0, 0}, turn, fraction) * state.forward;
            const auto rest = origin + heading * spec.length;
            const auto momentum = (state.tail - state.previous_tail) * (1 - spec.damping);
            auto tip = origin + rotation * (state.tail + momentum - origin) + movement;
            tip += spec.gravity * static_cast<float>(spec.step * spec.step);
            tip = glm::mix(tip, rest, spec.stiffness);
            const auto direction = constrain_accessory_tail(spec, tip, origin, heading, planar_normal, contacts);
            state.previous_tail = state.tail;
            state.tail = origin + direction * spec.length;
            state.sample_time = next;
        }
        state.anchor = anchor;
        state.forward = forward;
        state.time = time;
    }
    return constrain_accessory_tail(spec, state.tail, anchor, forward, planar_normal, contacts);
}

} // namespace av::vm
