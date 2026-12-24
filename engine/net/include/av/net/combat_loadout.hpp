#pragma once

#include "av/net/client_types.hpp"

namespace av::net {

struct PlayerLoadoutRules {
    std::vector<std::string> sidearms;
    std::array<double, 3> readySeconds{};
    std::map<std::string, double, std::less<>> weaponReadySeconds;
    std::string secondaryWeapon, meleeWeapon, meleeViewmodel, meleeSkin;

    [[nodiscard]] static PlayerLoadoutRules load(const std::filesystem::path& file);
    [[nodiscard]] int slot_for(std::string_view weapon) const;
    // The weapon a player who started with `start` holds in `slot` (0 primary, 1 sidearm, 2 melee).
    [[nodiscard]] std::string_view weapon_in_slot(std::string_view start, int slot) const;
    [[nodiscard]] double ready_seconds(int slot, const sim::WeaponDefinition&) const;
};

class CombatLoadout {
public:
    CombatLoadout(const sim::WeaponRules& weapons, const PlayerLoadoutRules& rules);
    void reset(std::string_view weapon);
    void equip_kit(std::string_view weapon, int ammo)
    {
        reset(weapon);
        gun_.magazine = ammo;
        gun_.equipReadyTick = static_cast<std::int64_t>(std::ceil(this->weapon().equipReadySeconds / sim::tick_seconds - 1e-9));
    }
    // A new Duel scene: same as reset, but a weapon that stays in hand keeps its equip age, so
    // the client does not replay the equip. Returns true when the held weapon changed.
    bool rearm(std::string_view weapon);
    bool select(int slot);
    void aim(std::uint32_t buttons);
    [[nodiscard]] std::optional<sim::WeaponShot> advance(const sim::PlayerInput& input,
        const sim::PlayerState& player, sim::Vec3 eye, sim::ShotRandom& random, bool frozen);
    [[nodiscard]] WeaponSnapshot snapshot() const;
    void restore(const WeaponSnapshot&);
    // Ages the weapon by one tick without simulating it, for phases where nothing is predicted.
    void idle() { ++gun_.tick; }
    [[nodiscard]] int active() const { return active_; }
    [[nodiscard]] const sim::WeaponDefinition& weapon() const { return *slots_[active_]; }
    [[nodiscard]] const sim::WeaponDefinition* weapon(int slot) const { return slots_[slot]; }
    [[nodiscard]] const sim::WeaponState& gun() const { return gun_; }
    [[nodiscard]] std::string_view start_weapon() const { return start_; }

private:
    const sim::WeaponRules* weapons_;
    const PlayerLoadoutRules* rules_;
    std::string_view start_;
    std::array<const sim::WeaponDefinition*, 3> slots_{};
    std::array<int, 3> magazines_{};
    int active_ = 0;
    sim::WeaponState gun_;
};

} // namespace av::net
