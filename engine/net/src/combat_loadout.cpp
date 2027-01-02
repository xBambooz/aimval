#include "av/net/combat_loadout.hpp"

#include "av/core/json.hpp"
#include "av/core/melee_motion.hpp"
#include "av/net/moves.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace av::net {

namespace {

// The wire word reserves three low bytes for slot magazines.
constexpr std::uint32_t primaryPressConsumed = 1u << 24;

std::uint16_t quantize_ads(double amount)
{
    return static_cast<std::uint16_t>(std::lround(std::clamp(amount, 0.0, 1.0) * 65535));
}

}

PlayerLoadoutRules PlayerLoadoutRules::load(const std::filesystem::path& file)
{
    const auto doc = read_json(file);
    PlayerLoadoutRules rules;
    rules.sidearms = doc.at("sidearms").get<std::vector<std::string>>();
    rules.secondaryWeapon = doc.at("secondaryWeapon").get<std::string>();
    rules.meleeWeapon = doc.at("meleeWeapon").get<std::string>();
    rules.meleeViewmodel = doc.at("meleeViewmodel").get<std::string>();
    rules.meleeSkin = doc.at("meleeSkin").get<std::string>();
    const auto& ready = doc.at("readySeconds");
    rules.readySeconds = {ready.at("primary").get<double>(), ready.at("secondary").get<double>(),
                          ready.at("melee").get<double>()};
    for (const auto& [weapon, seconds] : doc.at("weaponReadySeconds").items()) {
        rules.weaponReadySeconds.emplace(weapon, seconds.get<double>());
    }
    if (rules.sidearms.empty() || rules.secondaryWeapon.empty() || rules.meleeWeapon.empty() ||
        rules.meleeViewmodel.empty() || rules.meleeSkin.empty() ||
        std::ranges::any_of(rules.readySeconds, [](double seconds) { return !(seconds >= 0); })) {
        throw std::runtime_error("Invalid player-loadout.json");
    }
    return rules;
}

int PlayerLoadoutRules::slot_for(std::string_view weapon) const
{
    if (weapon == meleeWeapon || weapon == "knife") return 2;
    return std::ranges::find(sidearms, weapon) != sidearms.end() ? 1 : 0;
}

std::string_view PlayerLoadoutRules::weapon_in_slot(std::string_view start, int slot) const
{
    if (slot == slot_for(start)) return start;
    if (slot == 1) return secondaryWeapon;
    if (slot == 2) return meleeWeapon;
    return {};
}

double PlayerLoadoutRules::ready_seconds(int slot, const sim::WeaponDefinition& definition) const
{
    if (definition.equipReadySeconds > 0) return definition.equipReadySeconds;
    if (const auto found = weaponReadySeconds.find(definition.id);
        found != weaponReadySeconds.end()) return found->second;
    return readySeconds.at(slot);
}

CombatLoadout::CombatLoadout(const sim::WeaponRules& weapons, const PlayerLoadoutRules& rules)
    : weapons_(&weapons), rules_(&rules)
{
}

void CombatLoadout::reset(std::string_view start)
{
    active_ = rules_->slot_for(start);
    slots_ = {nullptr, &weapons_->weapon(rules_->secondaryWeapon), &weapons_->weapon(rules_->meleeWeapon)};
    slots_[active_] = &weapons_->weapon(start);
    start_ = weapon().id;
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        magazines_[i] = slots_[i] ? slots_[i]->magazineSize : 0;
    }
    gun_ = sim::equip_weapon(weapon());
}

bool CombatLoadout::rearm(std::string_view start, bool keepMelee)
{
    const auto* held = slots_[active_];
    if (keepMelee && held && held->id == rules_->meleeWeapon) {
        const auto melee = gun_;
        reset(start);
        active_ = 2;
        gun_ = melee;
        return false;
    }
    const auto age = gun_.tick;
    reset(start);
    if (held != slots_[active_]) return true;
    gun_.tick = age;
    return false;
}

bool CombatLoadout::select(int slot)
{
    if (slot < 0 || slot >= static_cast<int>(slots_.size()) || slot == active_ || !slots_[slot])
        return false;
    magazines_[active_] = gun_.magazine;
    active_ = slot;
    gun_ = sim::equip_weapon(weapon());
    gun_.magazine = magazines_[slot];
    gun_.equipReadyTick = std::llround(rules_->ready_seconds(slot, weapon()) / sim::tick_seconds);
    return true;
}

void CombatLoadout::aim(std::uint32_t buttons)
{
    sim::update_weapon_zoom(gun_, weapon(), requested_zoom(buttons));
}

std::optional<sim::WeaponShot> CombatLoadout::advance(const sim::PlayerInput& input,
    const sim::PlayerState& player, sim::Vec3 eye, sim::ShotRandom& random, bool frozen,
    const sim::MovementRules* movement, std::string_view meleeSkin, bool nominalCadence,
    bool suppressMovementError)
{
    sim::WeaponInput fire;
    fire.fire = input.shotCount != 0 && !(input.buttons & burstViewButton);
    fire.alternate = (input.buttons & alternateButton) != 0;
    fire.primaryHeld = primary_held(input);
    fire.primaryPressed = fire.fire && primary_pressed(input);
    if (fire.alternate && weapon().canFire && !weapon().automaticPrimary) {
        fire.fire = fire.fire && (fire.primaryHeld || fire.primaryPressed || input.shots.front().aim.has_value());
    }
    // Older clients and bots send shot requests without primary trigger metadata.
    fire.legacyPrimaryRefire = fire.fire && !fire.alternate && !fire.primaryHeld && !fire.primaryPressed;
    fire.reload = (input.buttons & reloadButton) != 0;
    fire.crouchHeld = (input.buttons & static_cast<std::uint32_t>(sim::MoveButton::crouch)) != 0;
    fire.blocked = frozen;
    fire.nominalCadenceExperiment = nominalCadence;
    fire.suppressMovementError = suppressMovementError;
    if (weapon().id == rules_->meleeWeapon) {
        fire.meleeSwingCount = melee::swing_count(meleeSkin);
    }
    auto pose = player;
    if (const auto& aim = input.shots.front().aim; movement && fire.fire && aim) {
        sim::PlayerInput shotInput;
        shotInput.yaw = aim->yaw;
        shotInput.pitch = aim->pitch;
        pose.view = movement->movement_input(shotInput).view;
    }
    auto shot = sim::step_weapon(gun_, weapon(), fire, pose, eye, random);
    if (shot && weapon().id == "bladestorm") gun_.alternateShot = shot->knifeBurst;
    return shot;
}

WeaponSnapshot CombatLoadout::snapshot() const
{
    const auto remaining = [&](std::int64_t end) {
        return static_cast<std::uint16_t>(std::clamp<std::int64_t>(end - gun_.tick, 0, 65535));
    };
    std::uint32_t magazines = 0;
    for (int i = 0; i < static_cast<int>(slots_.size()); ++i)
        magazines |= static_cast<std::uint32_t>(i == active_ ? gun_.magazine : magazines_[i]) << (8 * i);
    if (weapon().canFire && !weapon().automaticPrimary && gun_.firedThisPress) {
        magazines |= primaryPressConsumed;
    }
    const bool is_melee = weapon().id == "melee";
    const std::int64_t last_attack = is_melee
        ? std::max(gun_.melee.light_tick, gun_.melee.heavy_tick)
        : gun_.lastFireTick;
    const bool melee_heavy = is_melee && gun_.melee.heavy_tick > gun_.melee.light_tick;
    const std::uint8_t burst = is_melee
        ? static_cast<std::uint8_t>((melee_heavy ? 0x80u : 0u) | (gun_.melee.combo & 0x7fu))
        : static_cast<std::uint8_t>((gun_.alternateShot ? 0x80u : 0u) | (gun_.burstRemaining & 0x7fu));
    return {static_cast<std::uint8_t>(gun_.stance), static_cast<std::uint8_t>(active_ + 1),
        static_cast<std::uint8_t>(gun_.zoomLevel), burst,
        static_cast<std::uint16_t>(gun_.magazine),
        quantize_ads(gun_.adsAmount),
        remaining(gun_.reloadEndTick), remaining(gun_.equipReadyTick), remaining(gun_.zoomUnlockTick),
        0, 0, magazines, static_cast<std::uint16_t>(
            std::clamp<std::int64_t>(gun_.tick - last_attack + fireAgeBias, 0, 65535)), gun_.nominalCadence.lag};
}

void CombatLoadout::restore(const WeaponSnapshot& snapshot)
{
    restore(snapshot, false);
}

void CombatLoadout::restore(const WeaponSnapshot& snapshot, bool observing)
{
    if (!snapshot.slot || snapshot.slot > slots_.size() || !slots_[snapshot.slot - 1]) return;
    const bool slotChanged = select(snapshot.slot - 1);
    for (int i = 0; i < static_cast<int>(slots_.size()); ++i)
        magazines_[i] = static_cast<int>((snapshot.magazines >> (8 * i)) & 255u);
    gun_.magazine = snapshot.magazine;
    gun_.stance = std::min<unsigned>(snapshot.stance, 3);
    const double adsAmount = snapshot.ads / 65535.0;
    // A matching local snapshot can differ from the eased state by wire rounding alone.
    const bool adsChanged = observing ? adsAmount != gun_.adsAmount
                                      : snapshot.ads != quantize_ads(gun_.adsAmount);
    sim::restore_weapon_zoom(gun_, weapon(), snapshot.zoom, adsAmount,
                             slotChanged || adsChanged);
    const auto deadline = [&](auto duration) { return duration ? gun_.tick + duration : 0; };
    gun_.reloadEndTick = deadline(snapshot.reload);
    gun_.equipReadyTick = deadline(snapshot.equip);
    gun_.zoomUnlockTick = deadline(snapshot.zoomLock);
    gun_.nominalCadence.reset();
    if (snapshot.nominalPhase && snapshot.fireAge < 65535 && weapon().canFire) {
        const double rate = snapshot.zoom ? weapon().zoomFireRate : weapon().fireRate;
        if (std::isfinite(rate) && rate > 0 && rate <= sim::tick_rate) {
            gun_.nominalCadence.configure(sim::tick_rate / rate);
            if (gun_.nominalCadence.period) gun_.nominalCadence.lag = snapshot.nominalPhase;
        }
    }
    if (weapon().id == "melee") {
        constexpr auto never = std::numeric_limits<std::int64_t>::lowest() / 2;
        gun_.burstRemaining = 0;
        gun_.melee.combo = snapshot.burst & 0x7fu;
        gun_.melee.light_tick = never;
        gun_.melee.heavy_tick = never;
        gun_.pendingMelee.reset();
        if (snapshot.fireAge < 65535) {
            const auto last_attack = gun_.tick + fireAgeBias - snapshot.fireAge;
            const bool heavy = (snapshot.burst & 0x80u) != 0;
            gun_.melee.heavy = heavy;
            if (heavy) {
                gun_.melee.heavy_tick = last_attack;
            } else {
                gun_.melee.light_tick = last_attack;
            }
            if (!gun_.melee.inspect) {
                gun_.melee.tick = last_attack;
            }
        } else {
            gun_.melee.heavy = false;
            if (!gun_.melee.inspect) {
                gun_.melee.tick = -1;
            }
        }
    } else {
        if (weapon().canFire && !weapon().automaticPrimary) {
            gun_.firedThisPress = (snapshot.magazines & primaryPressConsumed) != 0;
        }
        gun_.burstRemaining = snapshot.burst & 0x7fu;
        gun_.alternateShot = (snapshot.burst & 0x80u) != 0;
        gun_.lastFireTick = gun_.tick + fireAgeBias - snapshot.fireAge;
    }
}

} // namespace av::net
