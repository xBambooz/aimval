#pragma once

#include "av/net/events.hpp"
#include "av/net/move_timing.hpp"
#include "av/sim/player_input.hpp"

namespace av::net {

inline constexpr std::size_t moveRedundancy = 4;
inline constexpr Tick maxMoveLead = tickRate;
inline constexpr std::uint32_t reloadButton = 1u << 25; // One-tick request.
// 0.3.1 sends use and reload on this one bit. Only the wire uses it.
inline constexpr std::uint32_t useReloadWireButton = 1u << 3;
inline constexpr std::uint32_t aimButton = 1u << 4;
inline constexpr std::uint32_t alternateButton = 1u << 5;
inline constexpr std::uint32_t slotButtons = 3u << 6;
inline constexpr std::uint32_t secondZoomButton = 1u << 8;
inline constexpr std::uint32_t burstViewButton = 1u << 9; // Shot view for a continuing burst.
// Kit buttons are held independently of zoom, burst and jump edges.
inline constexpr std::uint32_t kitButtons = 0x7fu << 16;
inline constexpr std::uint32_t kitFireButton = 1u << 21;
inline constexpr int fireAgeBias = 128;

inline constexpr std::uint32_t combat_shot_id(Tick tick)
{
    return static_cast<std::uint32_t>(tick % UINT32_MAX) + 1;
}

inline constexpr int requested_slot(std::uint32_t buttons)
{
    return static_cast<int>((buttons & slotButtons) >> 6) - 1;
}

inline constexpr int requested_zoom(std::uint32_t buttons)
{
    return !(buttons & aimButton) ? 0 : (buttons & secondZoomButton) ? 2 : 1;
}

// OnlineSession supplies a separate ShotView and otherwise leaves the request fraction at zero.
// Use three fraction values for the trigger so older servers still accept the same shot request.
inline constexpr std::uint16_t primaryHeldFraction = 0xfffc;
inline constexpr std::uint16_t primaryPressedFraction = 0xfffd;
inline constexpr std::uint16_t primaryHeldAndPressedFraction = 0xfffe;

inline bool primary_held(const sim::PlayerInput& input)
{
    const auto fraction = input.shots.front().fraction;
    return fraction == primaryHeldFraction || fraction == primaryHeldAndPressedFraction;
}

inline bool primary_pressed(const sim::PlayerInput& input)
{
    const auto fraction = input.shots.front().fraction;
    return input.shotCount && (fraction == primaryPressedFraction || fraction == primaryHeldAndPressedFraction);
}

inline bool consume_weapon_alternate(sim::PlayerInput& input)
{
    if (!(input.buttons & alternateButton)) return false;
    input.buttons &= ~alternateButton;
    const bool primary = (input.buttons & kitFireButton) || primary_held(input) || primary_pressed(input) ||
        input.shots.front().aim.has_value();
    if (!primary) input.shotCount = 0;
    return !primary;
}

struct ShotView {
    Tick tick = 0;
    std::uint16_t fraction = 0;
    std::uint64_t snapshotSequence = 0;
    std::uint64_t previousSequence = 0;
    bool operator==(const ShotView&) const = default;
};

using ShotViews = std::array<std::optional<ShotView>, sim::PlayerInput{}.shots.size()>;

struct ObservedViewInput {
    bool leftHanded = false;
    std::uint8_t slot = 0;
    std::optional<std::uint16_t> inspectTicks;
    bool operator==(const ObservedViewInput&) const = default;
};

void write_observed_input(Writer& out, const ObservedViewInput& input);
[[nodiscard]] bool read_observed_input(Reader& in, ObservedViewInput& input);

struct MoveBatch {
    std::array<sim::PlayerInput, moveRedundancy> moves{};
    std::uint8_t count = 0;
    std::array<ShotViews, moveRedundancy> views{};
    std::uint64_t eventAck = 0;
    DuelControl control = DuelControl::none;
    std::optional<SlotSkins> skins;
    // Only sent with changeMap. The id is one label byte plus up to maxDuelMapId bytes.
    std::string map;
    // Sent with buyWeapon and buyArmor. The id is one label byte plus up to maxDuelWeaponId bytes.
    std::string weapon;
    std::optional<ObservedViewInput> observedInput;
};

// Advertised in the welcome ACK, which legacy clients ignore.
inline constexpr std::uint64_t shotAimCapability = 1;

[[nodiscard]] std::string encode_moves(const MoveBatch& batch);
[[nodiscard]] std::optional<MoveBatch> decode_moves(Reader& body);
[[nodiscard]] sim::PlayerInput held_move(sim::PlayerInput input);
[[nodiscard]] sim::PlayerInput move_for_gap(sim::PlayerInput held, Tick now);

class MoveQueue {
public:
    void reset(std::uint16_t yaw)
    {
        *this = {};
        held_.yaw = yaw;
    }
    void insert(Tick now, const MoveBatch& batch, MoveQueueTiming* timing = nullptr);
    [[nodiscard]] sim::PlayerInput take(Tick now, ShotViews* views = nullptr, bool* fresh = nullptr,
                                         MoveQueueTiming* timing = nullptr);

private:
    struct QueuedMove {
        sim::PlayerInput input;
        ShotViews views;
        Tick acceptedAt;
    };
    std::array<std::optional<QueuedMove>, maxMoveLead> future_{};
    sim::PlayerInput held_;
};

} // namespace av::net
