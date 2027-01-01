#pragma once

#include <glm/vec2.hpp>

namespace av::net { struct TurnCodec; }

namespace av::agents {

class Locomotion;

struct TurnStep {
    int direction{};
    float angle{}, phase{};
    bool operator==(const TurnStep&) const = default;
};

struct TurnSettings {
    // Angles in rig-independent yaw radians.
    float stand_start{}, crouch_start{}, rate{}, max_twist{};
};

[[nodiscard]] bool plant_feet(bool eligible, glm::vec2 velocity);

struct PlantedTurn {
    void reset(float yaw);
    void update(float yaw, double dt, bool eligible, bool crouched, const TurnSettings& settings,
                double clip_seconds, float exit_seconds);

    [[nodiscard]] static PlantedTurn sample(const PlantedTurn& a, const PlantedTurn& b, float alpha);

    bool operator==(const PlantedTurn&) const = default;

    float heading{};
    TurnStep step, outgoing;
    float outgoing_weight{};

private:
    friend struct av::net::TurnCodec;
    double elapsed_{};
    double fade_left_{};
    double fade_duration_{};
    float aim_twist_{};
};

} // namespace av::agents
