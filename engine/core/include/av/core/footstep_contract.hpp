#pragma once

#include "av/core/step_surface.hpp"

#include <cstdint>
#include <glm/vec3.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace av {

enum class AudioViewpoint : std::uint8_t {
    local_1p,
    spectator_1p,
    third_person_ally,
    third_person_enemy,
    third_person_bot,
};

enum class StepGait : std::uint8_t {
    walk,
    run,
    crouch_walk,
    jump,
    land,
};

enum class FootstepState : std::uint8_t { unknown, normal };

// Plain spatial/mix parameters shared across av_core, av_net, av_audio, and client runtime.
// When listener is provided on a 3P request, Bank evaluates agent/gait attenuation & occlusion;
// otherwise Bank honors caller-supplied gain, pitch, low_pass_hz, and occluded directly.
struct FootstepMix {
    float gain{1.f};
    float pitch{1.f};
    float low_pass_hz{0.f};
    bool occluded{false};
    std::optional<glm::vec3> listener{};
};

struct FootstepRequest {
    std::string_view agent_id{};
    StepSurface surface{unknown_step_surface};
    StepGait gait{StepGait::run};
    AudioViewpoint viewpoint{AudioViewpoint::local_1p};
    std::uint64_t actor_id{0};
    std::uint64_t event_seq{0};
    std::optional<glm::vec3> position{};
    FootstepMix mix{};
    FootstepState state{FootstepState::unknown};
    bool occlusion_known{false};
};

struct FootstepVoiceSelection {
    std::string path;
    float gain{}, pitch{1.f}, low_pass_hz{};
    unsigned delay_ms{};
    float high_pass_hz{}, output_low_pass_hz{}, output_high_pass_hz{};
};

struct FootstepSelection {
    std::string event_id;
    std::string boot_profile;
    std::string clip_path;
    std::uint32_t variant_index{0};
    float pitch{1.f};
    float gain{0.f};
    bool spatial{false};
    glm::vec3 position{};
    std::vector<FootstepVoiceSelection> layers;
};

} // namespace av
