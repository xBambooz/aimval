#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace av::vm {

// What the hands play. A client driver fills it each frame from the simulation, the viewmodel
// plays it. `montage` is a key of the ability table, for example "hush.Q.equip" or "jett.C.outro".
struct AbilityPlay {
    std::string montage;       // Empty: no ability montage, the equipped item has the hands.
    float seconds{-1.f};       // Seconds since it started, before the montage's play rate.
    std::uint32_t serial{};    // New value for each start, also when the same montage restarts.
    std::string outgoing_montage; // A still-playing ability pose during an authored transition.
    float outgoing_seconds{-1.f};
    [[nodiscard]] bool active() const { return !montage.empty() && seconds >= 0; }
    bool operator==(const AbilityPlay&) const = default;
};

enum class AbilityNotifyKind : std::uint8_t { other, particle, audio, bone_hide, item_hide };

// One montage notify that fired. Every string view points into the loaded ability set and stays
// valid while the viewmodel lives.
struct AbilityNotify {
    std::string_view montage;   // Ability table key, as in AbilityPlay.
    std::string_view name;      // NotifyName in the montage, for example "TimedParticleEffect".
    std::string_view asset;     // Particle system, audio event or FXC object path. Empty if none.
    std::string_view socket;    // Socket or bone the notify names. Empty: the mesh root.
    AbilityNotifyKind kind{};
    float time{};               // Montage second it fires at.
    float duration{};           // Zero for a single event, the window length for a notify state.
    float late{};               // Seconds between `time` and the frame that reported it.
    std::uint32_t serial{};     // AbilityPlay::serial of the montage it came from.
    bool follow{true};          // False: placed once at the transform below.
    // Socket to camera, column major, metres, in the viewmodel camera space (its own FOV).
    std::array<float, 16> transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
};

}
