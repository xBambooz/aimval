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
    bool rearm(std::string_view weapon, bool keepMelee = false);
    bool select(int slot);
    void aim(std::uint32_t buttons);
    void refill_kit_weapon() { gun_.magazine = weapon().magazineSize; }
    // Observed players render from snapshots without advancing the local weapon simulation.
    void restore(const WeaponSnapshot&, bool observing);
    [[nodiscard]] std::optional<sim::WeaponShot> advance(const sim::PlayerInput& input,
        const sim::PlayerState& player, sim::Vec3 eye, sim::ShotRandom& random, bool frozen,
        const sim::MovementRules* movement = nullptr, std::string_view meleeSkin = {},
        bool nominalCadence = false, bool suppressMovementError = false);
    [[nodiscard]] WeaponSnapshot snapshot() const;
    void restore(const WeaponSnapshot&);
    // Ages the weapon by one tick without simulating it, for phases where nothing is predicted.
    void idle() { ++gun_.tick; gun_.nominalCadence.reset(); }
    void refill_ammo()
    {
        for (std::size_t i = 0; i < slots_.size(); ++i)
            if (slots_[i]) magazines_[i] = slots_[i]->magazineSize;
        gun_.magazine = magazines_[active_];
        gun_.reloadEndTick = 0;
    }
    // Confirmed FFA kill only. Preserve equip, fire/recoil cadence and inactive slots.
    void refill_active_on_deathmatch_kill()
    {
        if (active_ == 2 || !slots_[active_] || weapon().magazineSize <= 0) return;
        gun_.magazine = deathmatch_kill_magazine(weapon().id, gun_.magazine, weapon().magazineSize);
        magazines_[active_] = gun_.magazine;
        // The reload itself owns this exact zoom-lock deadline; do not remove
        // unrelated scope recovery locks.
        if (gun_.reloadEndTick && gun_.zoomUnlockTick == gun_.reloadEndTick - 1)
            gun_.zoomUnlockTick = 0;
        gun_.reloadEndTick = 0;
    }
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
