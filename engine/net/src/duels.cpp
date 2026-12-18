#include "av/net/duels.hpp"
#include "av/core/log.hpp"
#include "av/net/map_assets.hpp"
#include "av/net/moves.hpp"
#include "av/sim/scene_doc.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>
#include <set>
#include <stdexcept>
#include <utility>
#include <future>

namespace av::net {
namespace {

EventPoint event_point(sim::Vec3 v)
{
    return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
}

std::uint16_t hundredths(double value)
{
    return static_cast<std::uint16_t>(std::clamp(std::lround(value * 100), 0L, 65535L));
}

struct PendingHit {
    std::uint32_t shot;
    sim::HitZone zone;
    double damage;
    EventPoint point, origin;
    std::int8_t tagType = 0;
};

using enum DuelPhase;
constexpr Tick deathPresentation = 154;
constexpr Tick sceneTransition = 256;
constexpr Tick resumeCountdown = 3 * tickRate;
constexpr unsigned phase_bit(DuelPhase phase) { return 1u << static_cast<unsigned>(phase); }

bool valid_map_id(std::string_view name)
{
    return !name.empty() && name.size() <= maxDuelMapId
        && std::ranges::all_of(name, [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
           });
}

// Indexed by DuelPhase. Reconnect and termination use the same transitions as the tick.
constexpr std::array transitions{
    phase_bit(loading) | phase_bit(freeze) | phase_bit(complete),
    phase_bit(waiting) | phase_bit(freeze) | phase_bit(complete),
    phase_bit(waiting) | phase_bit(fight) | phase_bit(result) | phase_bit(paused) | phase_bit(complete),
    phase_bit(waiting) | phase_bit(death) | phase_bit(result) | phase_bit(paused) | phase_bit(complete),
    phase_bit(waiting) | phase_bit(result) | phase_bit(paused) | phase_bit(complete),
    phase_bit(waiting) | phase_bit(loading) | phase_bit(freeze) | phase_bit(complete),
    phase_bit(waiting) | phase_bit(freeze) | phase_bit(fight) | phase_bit(death) | phase_bit(complete),
    0u
};

class DuelRoom final : public RoomSimulation {
public:
    DuelRoom(DuelMap map, const sim::MovementRules& movement,
             std::shared_ptr<const DuelRules> rules, std::uint32_t seed, std::string_view weapon,
             std::string_view name, LoadDuelMap load, std::uint16_t sceneLimit, bool freePlay = false)
        : map_(std::move(map)), loadMap_(std::move(load)), movement_(movement),
          rules_(std::move(rules)), random_(seed), loadoutChoice_(weapon),
          anyLoadout_(weapon == "any"), freePlay_(freePlay),
          loadouts_{CombatLoadout(rules_->weapons, rules_->loadout),
                    CombatLoadout(rules_->weapons, rules_->loadout)}
    {
        seatWeapons_.fill(anyLoadout_ ? "vandal" : loadoutChoice_);
        state_.anyLoadout = anyLoadout_;
        state_.map = name;
        state_.mapGeneration = 1;
        state_.sceneLimit = sceneLimit;
        reset_doors();
        if (freePlay_) state_.phase = fight;
    }

    bool set_duel_timing(DuelTiming timing) override
    {
        if (freePlay_) return RoomSimulation::set_duel_timing(timing);
        timing_ = timing;
        return true;
    }

    PlayerStates step(Tick now, const std::array<PlayerMove, roomCapacity>& moves) override
    {
        now_ = now;
        moves_ = moves;
        fired_ = {};
        events_.clear();
        for (auto& hits : pendingHits_) hits.clear();
        if (mapDoorInteraction_ && doorCollision_ && state_.phase == fight) {
            std::array<sim::Vec3, roomCapacity> feet;
            std::size_t count = 0;
            for (std::size_t i = 0; i < players_.size(); ++i) {
                if (players_[i].id && players_[i].id == moves[i].id && health_[i] > 0) {
                    feet[count++] = players_[i].movement.position;
                }
            }
            doors_.update_proximity(sim::tick_seconds, std::span{feet.data(), count}, movement_.capsule());
        }
        stepStart_ = players_;
        if (state_.phase == fight && doors_.update(sim::tick_seconds)) {
            doors_.write_collision(*doorCollision_, &*doorProjectiles_);
        }
        if (freePlay_) {
            for (std::size_t i = 0; i < moves.size(); ++i) {
                const auto id = moves[i].id;
                if (!id) {
                    players_[i] = {};
                    stepTime_[i] = 0;
                    continue;
                }
                if (players_[i].id == id && health_[i] <= 0 && now < respawnAt_[i]) continue;
                if (players_[i].id != id || health_[i] <= 0) {
                    players_[i] = {id, map_.movement->spawns[i]};
                    loadouts_[i].reset(loadoutChoice_);
                    health_[i] = rules_->health;
                    equip_armor(i, loadoutChoice_);
                    damage_[i] = 0;
                    stepTime_[i] = 0;
                    foley(i, FoleyCue::equip);
                }
                prepare_weapon(i);
                move_player(i);
            }
            return players_;
        }
        if (moves[0].id == 0 || moves[1].id == 0) {
            if (state_.phase != waiting) end_session();
            for (std::size_t i = 0; i < moves.size(); ++i) {
                if (moves[i].id == 0) players_[i] = {};
            }
            return players_;
        }
        if (finished()) return players_;
        if (state_.phase != waiting && previousIds_[0] != 0 &&
            (moves[0].id != previousIds_[0] || moves[1].id != previousIds_[1])) {
            end_session();
            return players_;
        }
        if (state_.phase == death && now >= state_.deadline) {
            transition(result);
            state_.deadline = state_.nextFreeze;
        }
        if (state_.phase == waiting || (state_.phase == result && now >= state_.deadline)) {
            if (sessionWon_) end_session();
            else if (state_.phase == waiting && requestedMap_.empty() && !state_.map.empty()) {
                requestedMap_ = state_.map;
                begin_load();
                pendingMap_ = map_;
            } else if (requestedMap_.empty()) begin_round();
            else begin_load();
            return players_;
        }
        if (state_.phase == loading) {
            advance_load();
            return players_;
        }
        if (state_.phase == paused) {
            if (!state_.deadline || now < state_.deadline) return players_;
            const auto suspended = now - pausedAt_;
            state_.deadline = now + pausedRemaining_;
            if (state_.deathTick) state_.deathTick += suspended;
            if (state_.nextFreeze) state_.nextFreeze += suspended;
            if (fightStart_) fightStart_ += suspended;
            for (auto& sight : firstSight_) if (sight) *sight += suspended;
            for (std::size_t i = 0; i < smokes_.size(); ++i) {
                smokes_[i].form += suspended;
                state_.smokes[i].form = static_cast<std::uint32_t>(smokes_[i].form);
            }
            transition(pausedPhase_);
            state_.paused = false;
        }
        if ((state_.phase == freeze || state_.phase == fight)
            && (state_.votes == 3 || (solo_ && (state_.votes & 1) != 0))) {
            conclude(0, DuelEnd::skipped);
            return players_;
        }
        if (state_.phase == freeze) take_peeks(now >= state_.deadline);
        if (state_.phase == freeze && now >= state_.deadline) {
            transition(fight);
            fightStart_ = now;
            state_.deadline = now + timing_.limit.value_or(scene_.limit);
        }
        if (state_.phase == fight && now >= state_.deadline) {
            conclude(0, DuelEnd::timeout);
        }
        for (std::size_t i = 0; i < players_.size(); ++i) {
            auto& p = players_[i];
            const bool postKill = survivor_active() && health_[i] > 0;
            if (state_.phase == freeze || state_.phase == fight || postKill) prepare_weapon(i);
            if (state_.phase == DuelPhase::freeze) {
                const auto& input = moves[i].input;
                constexpr double radians = 2 * std::numbers::pi / 65536;
                p.movement.view = {input.yaw * radians,
                                   std::clamp(input.pitch * radians, -std::numbers::pi / 2,
                                              std::numbers::pi / 2)};
            } else if (state_.phase == DuelPhase::fight || postKill) {
                previousVelocity_[i] = p.movement.velocity;
                move_player(i);
            }
        }
        if (state_.phase == DuelPhase::fight) {
            for (std::size_t i = 0; i < roomCapacity; ++i) {
                // Only the reaction time of the first shot uses first sight.
                if (firstSight_[i] || shotStats_[i].fired) continue;
                if (duel_can_see(&projectiles(), movement_, players_[i].movement,
                                 players_[1 - i].movement, defaultSightConfig, smoke_spheres(now),
                                 &sightBlockers_[i]))
                    firstSight_[i] = now;
            }
        }
        return players_;
    }

    bool continuing_attack(std::size_t i) const override
    {
        if (!players_[i].id) return false;
        if (state_.phase != fight && !(survivor_active() && health_[i] > 0)) return false;
        const auto& gun = loadouts_[i].gun();
        return (gun.zoomLevel > 0 && gun.burstRemaining > 0) ||
            (gun.pendingMelee && gun.pendingMelee->tick <= gun.tick + 1);
    }

    void set_agent(std::size_t i, sim::AgentId agent) override
    {
        auto& a = abilities_[i];
        a = {};
        base_[i].reset();
        blocked_[i] = false;
        buttons_[i] = 0;
        if (agent == sim::AgentId::none) return;
        const auto& r = rules_->abilities;
        a.agent = agent;
        a.enabled = r.enabled;
        a.tailwindCharges = r.jett.tailwind.maxCharges;
        a.updraftCharges = r.jett.updraft.maxCharges;
        a.blades = r.jett.bladestormKnives;
        a.cloudburst.charges = r.jett.cloudburst.maxCharges;
        a.headhunterAmmo = rules_->weapons.weapon(r.chamber.headhunterWeapon).magazineSize;
        a.tourdeforceAmmo = rules_->weapons.weapon(r.chamber.tourdeforceWeapon).magazineSize;
        a.reyna.charges = r.reyna.devourCharges;
        a.raze.charges = r.raze.charges;
    }

    std::uint8_t kit_buttons(std::size_t i) const override { return buttons_[i]; }

    sim::AbilityView kit(std::size_t i) const override
    {
        if (!abilities_[i].enabled) return {};
        auto view = sim::ability_view(abilities_[i], rules_->abilities, now_);
        view.fireBlocked = blocked_[i];
        if (base_[i]) view.abilityWeapon = loadouts_[i].weapon().id;
        if (view.chamberActive) view.chamberWeapon = view.abilityWeapon;
        return view;
    }

    void set_skins(std::size_t seat, const SlotSkins& skins) override { skins_[seat] = skins; }

    Hitboxes hitboxes(const PlayerStates& players) const override
    {
        Hitboxes result{};
        for (std::size_t i = 0; i < players.size(); ++i) {
            if (players[i].id != 0 && health_[i] > 0 && state_.phase == DuelPhase::fight) {
                result[i].id = players[i].id;
                result[i].tick = now_;
                result[i].pose = players[i].movement;
                result[i].weapon = std::string(loadouts_[i].weapon().id);
                const auto weapon = loadouts_[i].snapshot();
                result[i].ads = weapon.ads;
                result[i].zoomLevel = weapon.zoom;
            }
        }
        return result;
    }

    std::uint64_t fire(const PlayerMove& shooter, sim::ShotInput, const Hitboxes& targets) override
    {
        const bool postKill = survivor_active();
        if (state_.phase != DuelPhase::fight && !postKill) return 0;
        const std::size_t i = shooter.id == players_[0].id ? 0 : 1;
        if (!shooter.id || fired_[i] || shooter.id != players_[i].id || health_[i] <= 0) return 0;
        fired_[i] = true;
        const auto shot = advance_weapon(i, true);
        if (!shot) return 0;
        if (postKill) {
            const auto resolved = sim::resolve_weapon_shot(projectiles(), rules_->weapons,
                                                           loadouts_[i].weapon(), *shot, {});
            const auto shotId = combat_shot_id(now_);
            for (const auto& pellet : resolved.pellets) {
                ShotEvent trace{shotId, static_cast<std::uint8_t>(i),
                    static_cast<std::uint8_t>(loadouts_[i].active() + 1), event_point(pellet.origin),
                    event_point(pellet.direction)};
                if (pellet.first) {
                    trace.impact = event_point(pellet.first->point);
                    trace.contact = true;
                }
                events_.emplace_back(trace);
            }
            return 0;
        }
        const bool firstShot = !shotStats_[i].fired;
        if (firstShot) {
            shotStats_[i].fired = true;
            shotStats_[i].counterStrafe = counter_strafing(i);
            if (firstSight_[i])
                reaction_[i] = static_cast<std::uint32_t>(now_ - *firstSight_[i]);
        }

        const std::size_t other = 1 - i;
        const auto target = shot->melee == sim::MeleeAttack::none
            ? targets[other] : hitboxes(players_)[other];
        sim::DrillBodies::Shapes storage;
        sim::ShotTarget actor{1, {}};
        if (target.pose && target.id == players_[other].id && health_[other] > 0) {
            const auto& p = *target.pose;
            sim::ActorBody targetBody = body_;
            if (!target.weapon.empty()) {
                targetBody.weapon = target.weapon;
                if (target.zoomLevel > 0 || target.ads >= 32768) {
                    targetBody.weaponPose = std::string("ads");
                }
            } else {
                const auto targetWeapon = loadouts_[other].snapshot();
                targetBody.weapon = std::string(loadouts_[other].weapon().id);
                if (targetWeapon.zoom > 0 || targetWeapon.ads >= 32768) {
                    targetBody.weaponPose = std::string("ads");
                }
            }
            const sim::DrillBodies::PlayerMotion motion{
                p.position, p.velocity, p.view.yaw, p.crouchAmount, p.grounded,
                static_cast<double>(target.tick) * sim::tick_seconds};
            actor.shapes = rules_->bodies.place(
                targetBody, sim::DrillBodies::player_pose(motion), storage);
            actor.position = p.position;
            actor.viewYaw = p.view.yaw;
        }
        const std::array actors{actor};
        const auto resolved = sim::resolve_weapon_shot(projectiles(), rules_->weapons,
                                                       loadouts_[i].weapon(), *shot, actors);
        if (resolved.pellets.empty()) return 0;
        const auto shotId = combat_shot_id(now_);
        double damage = 0;
        for (const auto& pellet : resolved.pellets) {
            ShotEvent trace{shotId, static_cast<std::uint8_t>(i),
                static_cast<std::uint8_t>(loadouts_[i].active() + 1), event_point(pellet.origin),
                event_point(pellet.direction)};
            if (pellet.first) {
                trace.impact = event_point(pellet.first->point);
                trace.contact = true;
            }
            auto contact = pellet.holes.begin();
            const auto apply_contact = [&](const sim::WallImpact& hole) {
                trace.impact = event_point(hole.point);
                trace.normal = event_point(hole.normal);
                trace.surface = static_cast<std::uint8_t>(hole.surface);
                trace.contact = true;
            };
            // A player impact belongs to the tracer. Emit separate events for wall decals.
            if (contact != pellet.holes.end() &&
                (!pellet.first || (!pellet.first->actor &&
                 glm::length(contact->point - pellet.origin) <= pellet.first->distance + 1e-6))) {
                apply_contact(*contact++);
            }
            events_.emplace_back(trace);
            for (; contact != pellet.holes.end(); ++contact) {
                apply_contact(*contact);
                trace.contactOnly = true;
                events_.emplace_back(trace);
            }
            const auto hit = [&](const sim::ShotImpact& impact) {
                if (impact.actor && impact.zone && impact.damage > 0) {
                    const auto tagType = static_cast<std::int8_t>(impact.wallMultiplier < 1 ? 2
                        : (resolved.pellets.size() > 1 && impact.distance > 10.0 ? 1 : 0));
                    pendingHits_[other].push_back({shotId, *impact.zone, impact.damage,
                                                 event_point(impact.point), trace.origin, tagType});
                    damage += impact.damage;
                }
            };
            if (pellet.first) hit(*pellet.first);
            for (const auto& impact : pellet.additional) hit(impact);
        }
        if (firstShot) shotStats_[i].hit = damage > 0;
        return damage > 0 ? target.id : 0;
    }

    void finish_tick() override
    {
        const bool postKill = survivor_active();
        if (state_.phase != fight && state_.phase != freeze && !postKill) return;
        std::array<bool, roomCapacity> dead{}, lethalHit{}, headshots{};
        for (std::size_t i = 0; i < players_.size(); ++i) {
            if (!players_[i].id || health_[i] <= 0) continue;
            if (!fired_[i]) static_cast<void>(advance_weapon(i, false));
            regenerate_armor(i, now_);
            if (state_.phase != fight) continue;
            for (const auto& hit : pendingHits_[i]) {
                auto& a = abilities_[i];
                if (sim::ability_protected(a, now_)) continue;
                if (a.enabled && a.iso.shield && hit.damage > 0) {
                    a.iso.shield = false;
                    a.iso.breakAt = now_;
                    continue;
                }
                const auto absorbed = health_[i] > 0
                    ? std::min(armor_[i], hit.damage * absorb_[i]) : 0;
                const auto lost = std::min(health_[i], hit.damage - absorbed);
                health_[i] -= lost;
                if (abilities_[i].agent == sim::AgentId::reyna)
                    abilities_[i].reyna.overheal = std::max(0.0, health_[i] - rules_->health);
                armor_[i] -= absorbed;
                damage_[1 - i] += lost + absorbed;
                if (lost + absorbed > 0) hurtAt_[i] = now_;
                if (lost + absorbed > 0) {
                    if (health_[i] > 0) {
                        sim::apply_hit_tag(players_[i].movement, hit.tagType);
                    }
                    const auto zone = static_cast<std::size_t>(hit.zone);
                    if (zone < shotStats_[1 - i].zoneHits.size())
                        ++shotStats_[1 - i].zoneHits[zone];
                }
                if (lost > 0 && health_[i] <= 0) {
                    headshots[i] = hit.zone == sim::HitZone::head;
                    state_.deathRegion[i] = static_cast<std::uint8_t>(hit.zone);
                    state_.deathDamage[i] = static_cast<std::uint8_t>(
                        std::clamp(std::lround(hit.damage), 0L, 255L));
                    const auto& position = players_[i].movement.position;
                    const auto yaw = players_[i].movement.view.yaw + std::numbers::pi;
                    const auto angle = std::atan2(hit.origin[0] - position.x, hit.origin[2] - position.z) - yaw;
                    state_.deathFrom[i] = static_cast<std::int8_t>(std::lround(
                        std::atan2(std::sin(angle), std::cos(angle)) * 127 / std::numbers::pi));
                }
                events_.emplace_back(HitEvent{hit.shot, static_cast<std::uint8_t>(1 - i),
                    static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(hit.zone),
                    hundredths(lost + absorbed), hundredths(absorbed), hit.point, hit.origin});
            }
            lethalHit[i] = health_[i] <= 0;
            dead[i] = lethalHit[i] || players_[i].movement.inKillVolume;
            if (dead[i]) health_[i] = 0;
        }
        if (state_.phase != fight) return;
        for (std::size_t victim = 0; victim < players_.size(); ++victim) {
            if (!dead[victim]) continue;
            if (freePlay_) respawnAt_[victim] = now_ + sceneTransition;
            const auto killer = 1 - victim;
            if (!players_[killer].id) continue;
            if (abilities_[killer].enabled && lethalHit[victim]) {
                const sim::AbilityKill kill{static_cast<std::uint32_t>(victim + 1), players_[victim].movement.position};
                std::vector<sim::AbilityEvent> events;
                sim::ability_on_kill(abilities_[killer], rules_->abilities, now_, 1, events,
                                     std::span(&kill, 1), eye(killer), &projectiles());
            }
            const auto& loadout = loadouts_[killer];
            events_.emplace_back(KillEvent{static_cast<std::uint8_t>(killer),
                static_cast<std::uint8_t>(victim), hundredths(health_[killer]),
                hundredths(armor_[killer]), headshots[victim],
                lethalHit[victim] ? loadout.weapon().id : std::string{},
                lethalHit[victim] ? skins_[killer][loadout.active()] : std::string{}});
        }
        if (!freePlay_ && (dead[0] || dead[1]))
            conclude(dead[0] == dead[1] ? 0 : (dead[0] ? 2 : 1), DuelEnd::elimination);
    }

    std::span<const EventPayload> events() const override { return events_; }

    bool can_join_previous_protocol() const override { return doors_.packed_state() == 0; }
    void set_map_door_interaction(bool enabled) override { mapDoorInteraction_ = enabled; }

    void personalize(Snapshot& snapshot, std::size_t i) const override
    {
        snapshot.mapDoors = doors_.packed_state();
        auto view = state_;
        view.slot = static_cast<std::uint8_t>(i);
        view.attacker = state_.round != 0 && i == attacker_;
        view.anyLoadout = anyLoadout_;
        if (state_.round != 0) {
            view.weapon = base_[i] ? loadouts_[i].weapon().id : seatWeapons_[i];
            view.otherWeapon = base_[1 - i] ? loadouts_[1 - i].weapon().id : seatWeapons_[1 - i];
            for (const auto& a : abilities_) {
                if (!a.enabled || a.agent != sim::AgentId::jett) continue;
                for (const auto& zone : a.cloudburst.zones) {
                    const auto age = static_cast<std::int64_t>(now_) - zone.bornTick;
                    if (zone.bornTick < 0 || age >= rules_->abilities.jett.cloudburst.lifeTicks
                        || view.smokes.size() >= maxSceneSmokes) continue;
                    DuelSmokeState smoke;
                    smoke.agent = *smoke_agent_index("jett");
                    smoke.form = static_cast<std::uint32_t>(zone.bornTick);
                    for (int axis = 0; axis < 3; ++axis)
                        smoke.position[axis] = static_cast<std::int32_t>(std::lround(zone.position[axis] * 1000));
                    view.smokes.push_back(smoke);
                }
            }
            const auto peek = scene_.sides[view.attacker ? 0 : 1].peek;
            view.peek = {static_cast<std::int32_t>(std::lround(peek.x * 1000)),
                         static_cast<std::int32_t>(std::lround(peek.z * 1000))};
            view.enemyPulse = enemyPulse_[i];
        }
        if (!freePlay_ && state_.round == 0)
            snapshot.players[1 - i] = {};
        for (std::size_t seat = 0; seat < roomCapacity; ++seat) {
            if (!snapshot.players[seat].id) continue;
            if (!freePlay_ && !state_.round) continue;
            auto& weapon = snapshot.players[seat].weapon;
            weapon = loadouts_[seat].snapshot();
            weapon.health = hundredths(health_[seat]);
            weapon.armor = hundredths(armor_[seat]);
        }
        if (!freePlay_) snapshot.duel = std::move(view);
    }

    std::uint32_t round() const override { return state_.round; }
    bool finished() const override { return state_.phase == DuelPhase::complete; }
    const DuelState* duel_state() const override { return freePlay_ ? nullptr : &state_; }
    void wait_for_reconnect(Tick now) override
    {
        abandon_scene(now);
        if (!transition(waiting)) return;
        clear_load();
        state_.deadline = 0;
        state_.paused = false;
        state_.votes = 0;
        previousIds_ = {};
    }
    void end_session(Tick now = 0) override
    {
        abandon_scene(now);
        if (!transition(complete)) return;
        clear_load();
        state_.deadline = 0;
        state_.paused = false;
        state_.votes = 0;
    }
    bool request_map(std::string_view name) override
    {
        if (!loadMap_ || finished() || state_.phase == loading || !valid_map_id(name)
            || name == state_.map) {
            return false;
        }
        requestedMap_ = name;
        return true;
    }
    void duel_control(std::size_t seat, DuelControl command, const DuelState& seen, Tick now,
                      std::string_view map = {}) override
    {
        if (seat >= roomCapacity) return;
        const auto bit = static_cast<std::uint8_t>(1u << seat);
        if (state_.phase == loading && seen.phase == loading && seen.loadId == state_.loadId) {
            if (command == DuelControl::mapReady) mapReady_ |= bit;
            if (command == DuelControl::mapFailed) state_.deadline = now;
        }
        if (seat == 0 && command == DuelControl::endSession) {
            const bool sameScene = seen.round == state_.round
                && seen.mapGeneration == state_.mapGeneration;
            const bool sameLoad = state_.phase == loading && seen.phase == loading
                && seen.loadId == state_.loadId;
            if ((sameScene || sameLoad) && !finished() && state_.phase != waiting) end_session(now);
            return;
        }
        if (seen.round == 0 || seen.round != state_.round || seen.mapGeneration != state_.mapGeneration)
            return;
        const auto phase = state_.phase;
        const bool playing = phase == freeze || phase == fight;
        if (command == DuelControl::skip && playing) state_.votes |= bit;
        if (is_flag_control(command) && !((state_.flags | state_.flagFailures) & bit)
            && (playing || phase == death || phase == result)) {
            state_.flags |= bit;
            pendingFlags_.push_back({static_cast<std::uint8_t>(seat), flag_reason(command),
                                     state_.round, state_.mapGeneration, now, scene_.id});
        }
        if (seat == 0 && command == DuelControl::changeMap) {
            if (map == "random" && state_.phase != loading && !finished() && requestedMap_.empty()) {
                std::vector<std::string_view> choices;
                for (const auto id : duel_map_ids()) {
                    if (id != state_.map) choices.push_back(id);
                }
                if (!choices.empty()) {
                    std::uniform_int_distribution<std::size_t> choose(0, choices.size() - 1);
                    (void)request_map(choices[choose(random_)]);
                }
            } else if (map != "random") {
                (void)request_map(map);
            }
        }
        if (seat == 0 && command == DuelControl::pause && (playing || phase == death)) {
            pausedPhase_ = phase;
            pausedAt_ = now;
            pausedRemaining_ = state_.deadline > now ? state_.deadline - now : 0;
            transition(paused);
            state_.paused = true;
            state_.deadline = 0;
        }
        if (seat == 0 && command == DuelControl::resume && phase == paused && !state_.deadline)
            state_.deadline = now + resumeCountdown;
        constexpr std::array<std::string_view, 22> guns{
            "classic", "shorty", "frenzy", "ghost", "bandit", "sheriff", "headhunter",
            "stinger", "spectre", "bucky", "judge", "bulldog", "guardian", "warden",
            "phantom", "vandal", "marshal", "outlaw", "operator", "tourdeforce", "ares", "odin"};
        const auto tier = rules_->loadoutTiers.find(loadoutChoice_);
        const bool allowed = tier == rules_->loadoutTiers.end()
            || std::ranges::find(tier->second, map) != tier->second.end();
        const bool sameOwner = boughtWeaponOwners_[seat] == moves_[seat].id;
        const bool canBuy = duel_buy_phase(phase) && health_[seat] > 0;
        if (command == DuelControl::buyArmor && canBuy
            && rules_->armorKinds.contains(map)
            && !(sameOwner && boughtArmor_[seat] == map)) {
            claim_seat(seat);
            boughtArmor_[seat] = std::string(map);
            equip_armor(seat, seatWeapons_[seat]);
            foley(seat, FoleyCue::equip);
        }
        if (command == DuelControl::buyWeapon && canBuy && allowed
            && std::ranges::find(guns, map) != guns.end()) {
            claim_seat(seat);
            boughtWeapons_[seat] = std::string(map);
            // The client repeats a buy until confirmed, which must not refill the gun in hand.
            if (seatWeapons_[seat] != map) {
                seatWeapons_[seat] = std::string(map);
                loadouts_[seat].reset(seatWeapons_[seat]);
                // Default armor follows the gun in the freeze only, so a live buy cannot refill it.
                if (phase == freeze) equip_armor(seat, seatWeapons_[seat]);
                foley(seat, FoleyCue::equip);
            }
        }
    }
    [[nodiscard]] std::vector<DuelFlag> take_flags() override
    {
        return std::exchange(pendingFlags_, {});
    }
    void fail_flag(const DuelFlag& flag) override
    {
        if (flag.round != state_.round || flag.mapGeneration != state_.mapGeneration) return;
        const auto bit = static_cast<std::uint8_t>(1u << flag.seat);
        state_.flags &= static_cast<std::uint8_t>(~bit);
        state_.flagFailures |= bit;
    }
    void set_solo(bool solo) override { solo_ = solo; }
    std::size_t duel_storage_bytes() const override { return sizeof(*this); }
    std::string_view setup_id() const override { return scene_.id; }
    const sim::ProjectileWorld* projectile_world() const override
    {
        return &projectiles();
    }
    const sim::CollisionWorld* collision_world() const override
    {
        return &collision();
    }
    void enable_bot_peeks() override { botPeeks_ = true; }

    std::optional<DuelBotHint> bot_hint(std::size_t seat) const override
    {
        if (state_.round == 0 || seat >= roomCapacity) return {};
        const auto& enemy = scene_.sides[(1 - seat) == attacker_ ? 0 : 1];
        DuelBotHint hint;
        hint.round = state_.round;
        hint.enemySpawn = (enemy.low + enemy.high) * 0.5;
        if (enemy.peek != sim::Vec3{}) hint.enemyPeek = enemy.peek;
        const auto& own = scene_.sides[seat == attacker_ ? 0 : 1];
        if (own.peekTurn != sim::Vec3{}) hint.ownPeekTurn = own.peekTurn;
        return hint;
    }

private:
    const sim::CollisionWorld& collision() const
    {
        return doorCollision_ ? *doorCollision_ : map_.movement->collision;
    }

    const sim::ProjectileWorld& projectiles() const
    {
        return doorProjectiles_ ? *doorProjectiles_ : map_.movement->projectiles;
    }

    void reset_doors()
    {
        doors_ = map_.movement->doors;
        doorCollision_.reset();
        doorProjectiles_.reset();
        if (!doors_.empty()) {
            doorCollision_.emplace(map_.movement->collision);
            doorProjectiles_.emplace(map_.movement->projectiles);
            doors_.write_collision(*doorCollision_, &*doorProjectiles_);
        }
    }

    bool survivor_active() const
    {
        return state_.phase == death
            || (state_.phase == result && state_.result.reason == DuelEnd::elimination);
    }

    bool transition(DuelPhase next)
    {
        if (!(transitions[static_cast<std::size_t>(state_.phase)] & phase_bit(next))) return false;
        state_.phase = next;
        return true;
    }

    void clear_load()
    {
        requestedMap_.clear();
        state_.loadingMap.clear();
        pendingMap_.reset();
        mapReady_ = 0;
    }

    void begin_load()
    {
        transition(loading);
        state_.loadingMap = std::move(requestedMap_);
        ++state_.loadId;
        state_.deadline = now_ + duelLoadTimeout;
        state_.nextFreeze = 0;
    }

    void advance_load()
    {
        if (now_ < state_.deadline) {
            if (!pendingMap_) {
                try {
                    pendingMap_ = loadMap_(state_.loadingMap);
                } catch (const MapLoading&) {
                    return;
                }
            }
            if (pendingMap_ && mapReady_ != 3) return;
            if (pendingMap_ && state_.loadingMap != state_.map) {
                map_ = std::move(*pendingMap_);
                reset_doors();
                state_.map = state_.loadingMap;
                ++state_.mapGeneration;
                state_.result = {};
                list_.reset();
                deck_.clear();
                used_.clear();
            }
        }
        clear_load();
        begin_round();
    }

    double sample(double low, double high)
    {
        return std::lerp(low, high, std::generate_canonical<double, 53>(random_));
    }

    void refresh_deck()
    {
        const auto& latest = map_.lists->latest();
        if (latest != list_) {
            std::set<std::string_view> current;
            for (const auto& setup : latest->scenes) current.insert(setup.id);
            std::erase_if(deck_, [&](const auto& id) { return !current.contains(id); });
            std::set<std::string_view> remaining;
            for (const auto& id : deck_) remaining.insert(id);
            std::vector<std::string> added;
            for (const auto& setup : latest->scenes) {
                if (!used_.contains(setup.id) && !remaining.contains(setup.id))
                    added.push_back(setup.id);
            }
            if (!added.empty()) {
                for (auto& id : added) deck_.push_back(std::move(id));
                std::shuffle(deck_.begin(), deck_.end(), random_);
            }
            list_ = latest;
        }
        if (deck_.empty()) {
            used_.clear();
            for (const auto& setup : list_->scenes) deck_.push_back(setup.id);
            std::shuffle(deck_.begin(), deck_.end(), random_);
        }
        if (deck_.size() > 1 && deck_.back() == scene_.id)
            std::swap(deck_.front(), deck_.back());
    }

    // Purchases belong to the player in the seat, not to the seat.
    void claim_seat(std::size_t seat)
    {
        if (boughtWeaponOwners_[seat] != moves_[seat].id) {
            boughtWeapons_[seat].clear();
            boughtArmor_[seat].clear();
        }
        boughtWeaponOwners_[seat] = moves_[seat].id;
    }

    void equip_armor(std::size_t seat, const std::string& weapon)
    {
        hurtAt_[seat] = 0;
        const auto kind = rules_->armorKinds.find(boughtArmor_[seat]);
        if (kind != rules_->armorKinds.end()) {
            const auto& [points, absorb, pool] = kind->second;
            armor_[seat] = armorMax_[seat] = points;
            absorb_[seat] = absorb;
            pool_[seat] = pool;
            return;
        }
        const auto found = rules_->loadoutArmor.find(weapon);
        armor_[seat] = armorMax_[seat] =
            found == rules_->loadoutArmor.end() ? rules_->armor : found->second;
        absorb_[seat] = rules_->absorption;
        pool_[seat] = 0;
    }

    // Regen armor refills 10 per second, 3 s after the last hit.
    void regenerate_armor(std::size_t seat, Tick now)
    {
        if (pool_[seat] <= 0 || !hurtAt_[seat] || now < hurtAt_[seat] + 3 * tickRate) return;
        const double restored = std::max(0.0, std::min(
            {armorMax_[seat] - armor_[seat], pool_[seat], 10.0 / tickRate}));
        armor_[seat] += restored;
        pool_[seat] -= restored;
    }

    // Smokes of the scene, formed relative to this round's start. Delay 0 is already formed.
    void arm_smokes()
    {
        smokes_.clear();
        state_.smokes.clear();
        for (const auto& smoke : scene_.smokes) {
            const auto* kind = rules_->smokes.find(smoke.agent);
            if (!kind) continue;
            const Tick delay = smoke_ticks(smoke.delay);
            const Tick form = now_ + delay;
            smokes_.push_back({smoke.agent, smoke.position, form});
            DuelSmokeState wire;
            wire.agent = smoke.agent;
            for (int axis = 0; axis < 3; ++axis) {
                wire.position[axis] = static_cast<std::int32_t>(std::lround(smoke.position[axis] * 1000));
            }
            wire.form = static_cast<std::uint32_t>(form);
            state_.smokes.push_back(wire);
        }
    }

    std::vector<SmokeSphere> smoke_spheres(Tick now) const
    {
        auto spheres = active_smokes(smokes_, rules_->smokes, now);
        const auto& cb = rules_->abilities.jett.cloudburst;
        for (const auto& a : abilities_) {
            if (!a.enabled || a.agent != sim::AgentId::jett) continue;
            for (const auto& zone : a.cloudburst.zones) {
                const auto age = static_cast<std::int64_t>(now) - zone.bornTick;
                if (zone.bornTick >= 0 && age >= 0 && age < cb.lifeTicks)
                    spheres.push_back({zone.position, cb.radius * sim::cloudburst_scale(cb, age)});
            }
        }
        return spheres;
    }

    // Each side spawns on its primary area or one of its extra areas, drawn fresh every round.
    // A side that moves needs new peek waypoints, which depend on both spawn centres.
    void pick_spawns()
    {
        bool moved = false;
        for (auto& side : scene_.sides) {
            std::uniform_int_distribution<std::size_t> pick(0, side.alts.size());
            const auto choice = side.alts.empty() ? 0 : pick(random_);
            if (choice > 0) {
                DuelSide chosen = std::move(side.alts[choice - 1]);
                side = std::move(chosen);
                moved = true;
            }
            side.alts.clear();
        }
        peeks_ = {};
        if (!moved) return;
        for (auto& side : scene_.sides) side.peek = (side.low + side.high) * 0.5;
        // Only bots read the peek, so PvP rooms skip the search, which takes up to half a second.
        // shortcut: a bot round still waits for it in take_peeks, cache peeks per spawn pair if
        // one server hosts many bot rooms.
        if (!botPeeks_) return;
        peeks_ = std::async(std::launch::async,
            [scene = scene_, map = map_.movement, rules = movement_]() mutable {
                find_duel_peeks(std::span(&scene, 1), *map, rules);
                return scene.sides;
            });
    }

    void take_peeks(bool wait)
    {
        using namespace std::chrono_literals;
        if (!peeks_.valid() || (!wait && peeks_.wait_for(0s) != std::future_status::ready)) return;
        const auto sides = peeks_.get();
        for (std::size_t i = 0; i < sides.size(); ++i) {
            scene_.sides[i].peek = sides[i].peek;
            scene_.sides[i].peekTurn = sides[i].peekTurn;
        }
    }

    void begin_round()
    {
        refresh_deck();
        const auto selected = std::ranges::find(list_->scenes, deck_.back(), &DuelSetup::id);
        scene_ = *selected;
        pick_spawns();
        setup_ = static_cast<std::uint16_t>(selected - list_->scenes.begin());
        used_.insert(std::move(deck_.back()));
        deck_.pop_back();
        av::log(av::LogLevel::info, "Duel round scene=" + scene_.id
            + " deck=" + std::to_string(deck_.size() + 1)
            + "/" + std::to_string(list_->scenes.size()));
        attacker_ = scene_.playerAttacker ? (*scene_.playerAttacker ? 0 : 1)
            : (state_.round % 2 == 0 ? random_() & 1 : 1 - attacker_);
        ++state_.round;
        transition(freeze);
        const auto freeze = timing_.freeze.value_or(scene_.freeze);
        state_.deadline = now_ + (state_.round == 1 ? freeze : decltype(freeze){});
        state_.deathTick = state_.nextFreeze = 0;
        state_.deathRegion = {1, 1};
        state_.deathDamage = {};
        state_.deathFrom = {};
        arm_smokes();
        state_.votes = state_.flags = state_.flagFailures = 0;
        fightStart_ = 0;
        firstSight_ = {};
        reaction_ = {};
        damage_ = {};
        stepTime_ = {};
        shotStats_ = {};
        previousVelocity_ = {};
        health_.fill(rules_->health);
        for (std::size_t i = 0; i < roomCapacity; ++i) {
            set_agent(i, abilities_[i].agent);
            if (boughtWeaponOwners_[i] != moves_[i].id) {
                boughtWeapons_[i].clear();
                boughtArmor_[i].clear();
            }
        }
        if (anyLoadout_) {
            state_.anyLoadout = true;
            state_.weapon = "vandal";
        } else {
            state_.anyLoadout = false;
            state_.weapon = loadoutChoice_;
            if (const auto found = rules_->loadoutTiers.find(loadoutChoice_);
                found != rules_->loadoutTiers.end()) {
                const auto& tier = found->second;
                std::uniform_int_distribution<std::size_t> index(0, tier.size() - 1);
                state_.weapon = tier[index(random_)];
            }
        }
        for (std::size_t i = 0; i < roomCapacity; ++i) {
            seatWeapons_[i] = boughtWeapons_[i].empty() ? state_.weapon : boughtWeapons_[i];
            equip_armor(i, seatWeapons_[i]);
        }
        const auto& capsule = movement_.capsule();
        const sim::Vec3 lift(0, capsule.halfHeight, 0);
        constexpr int maxSpawnAttempts = 32;
        const auto separated = [&](std::size_t seat, sim::Vec3 stand) {
            if (seat == 0) return true;
            const auto delta = stand - players_[0].movement.position;
            const auto vertical = std::max(0.0, std::abs(delta.y)
                - 2 * (capsule.halfHeight - capsule.radius));
            return std::hypot(delta.x, delta.z, vertical) >= 2 * capsule.radius;
        };
        for (std::size_t i = 0; i < players_.size(); ++i) {
            const auto& side = scene_.sides[i == attacker_ ? 0 : 1];
            sim::PlayerState p;
            bool spawned = false;
            for (int attempt = 0; attempt < maxSpawnAttempts; ++attempt) {
                const sim::Vec3 feet{sample(side.low.x, side.high.x),
                                     sample(side.low.y, side.high.y),
                                     sample(side.low.z, side.high.z)};
                const auto landed = map_.movement->collision.move(feet + lift, {}, capsule, true);
                const auto stand = landed.center - lift;
                if (landed.grounded && !landed.hitWall && std::abs(stand.y - feet.y) <= 0.16
                    && !map_.movement->collision.overlaps_capsule(
                        landed.center + sim::Vec3(0, 0.01, 0), capsule.radius - 0.01,
                        capsule.halfHeight - capsule.radius)
                    && !(map_.movement->projectiles.triangle_count() > 0
                         && map_.movement->projectiles.raycast_solid(
                                stand + sim::Vec3(0, 0.3, 0), {0, 1, 0},
                                2 * capsule.halfHeight - 0.3))
                    && !map_.movement->collision.in_kill_volume(feet)
                    && !map_.movement->collision.in_kill_volume(stand)
                    && separated(i, stand)) {
                    p.position = stand;
                    p.grounded = true;
                    spawned = true;
                    break;
                }
            }
            if (!spawned) {
                if (!side.checkedSpawns.empty()) {
                    std::vector<sim::Vec3> candidates;
                    for (const auto& candidate : side.checkedSpawns) {
                        if (separated(i, candidate)) candidates.push_back(candidate);
                    }
                    const auto& pool = candidates.empty() ? side.checkedSpawns : candidates;
                    std::uniform_int_distribution<std::size_t> index(0, pool.size() - 1);
                    p.position = pool[index(random_)];
                    p.grounded = true;
                } else {
                    p.position = {sample(side.low.x, side.high.x), sample(side.low.y, side.high.y),
                                  sample(side.low.z, side.high.z)};
                    const auto ground = map_.movement->collision.move(p.position + lift, {}, capsule, true);
                    p.position = ground.center - lift;
                    p.grounded = ground.grounded;
                }
            }
            p.view.yaw = sample(side.yawLow, side.yawHigh);
            players_[i] = {moves_[i].id, p};
            previousIds_[i] = moves_[i].id;
            if (loadouts_[i].rearm(seatWeapons_[i]) || state_.round == 1) foley(i, FoleyCue::equip);
        }
        constexpr double pulseScatterMeters = 4.5;
        for (std::size_t i = 0; i < players_.size(); ++i) {
            const double radius = pulseScatterMeters * std::sqrt(sample(0.0, 1.0));
            const double angle = sample(0.0, 2.0 * std::numbers::pi);
            const auto& enemyPos = players_[1 - i].movement.position;
            enemyPulse_[i] = {
                static_cast<std::int32_t>(std::lround((enemyPos.x + radius * std::cos(angle)) * 1000)),
                static_cast<std::int32_t>(std::lround((enemyPos.z + radius * std::sin(angle)) * 1000))};
        }
    }

    sim::Vec3 eye(std::size_t i) const
    {
        const auto& p = players_[i].movement;
        return movement_.interpolate(p, p, 1).eye;
    }

    void foley(std::size_t i, FoleyCue cue)
    {
        events_.emplace_back(FoleyEvent{static_cast<std::uint8_t>(i), cue,
                                        event_point(players_[i].movement.position)});
    }

    void end_kit_weapon(std::size_t i)
    {
        loadouts_[i] = *base_[i];
        base_[i].reset();
        abilities_[i].bladestormActive = abilities_[i].chamberActive = false;
    }

    void kit_weapon(std::size_t i, sim::AbilityWeaponRequest request)
    {
        using enum sim::AbilityWeaponRequest;
        auto& a = abilities_[i];
        const auto& r = rules_->abilities;
        std::string_view id;
        int ammo = 0;
        if (request == bladeStorm && r.jett.bladestorm) {
            id = r.jett.bladestormWeapon;
            ammo = a.blades;
        } else if (request == chamberHeadhunter && r.chamber.headhunter) {
            id = r.chamber.headhunterWeapon;
            ammo = a.headhunterAmmo;
        } else if (request == chamberTourdeForce && r.chamber.tourdeforce) {
            id = r.chamber.tourdeforceWeapon;
            ammo = a.tourdeforceAmmo;
        } else return;
        if (base_[i] && loadouts_[i].weapon().id == id) return end_kit_weapon(i);
        if (ammo <= 0) return;
        if (!base_[i]) base_[i] = loadouts_[i];
        loadouts_[i].equip_kit(id, ammo);
        a.bladestormActive = request == bladeStorm;
        a.chamberActive = !a.bladestormActive;
        foley(i, FoleyCue::equip);
    }

    void prepare_weapon(std::size_t i)
    {
        auto& loadout = loadouts_[i];
        const auto buttons = moves_[i].input.buttons;
        if (base_[i] && (requested_slot(buttons) >= 0 || loadout.gun().magazine <= 0))
            end_kit_weapon(i);
        if (loadout.select(requested_slot(buttons))) foley(i, FoleyCue::equip);
        loadout.aim(buttons);
    }

    void move_kit(std::size_t i, std::span<const sim::MovementBlocker> blockers)
    {
        auto& a = abilities_[i];
        const auto& r = rules_->abilities;
        auto& p = players_[i].movement;
        const auto& input = moves_[i].input;
        auto move = movement_.movement_input(input);
        const auto bits = static_cast<std::uint8_t>((input.buttons & kitButtons) >> 16);
        auto actions = sim::ability_input_from_buttons(bits << 8, buttons_[i] << 8);
        actions.glideHeld = (bits & 64) != 0;
        actions.weaponKeyPressed = requested_slot(input.buttons) >= 0;
        buttons_[i] = bits;
        double floor = std::numeric_limits<double>::infinity();
        if (actions.glideHeld && !p.grounded && p.velocity.y < 0) {
            const auto& g = r.jett.glide;
            const auto hit = map_.movement->collision.floor_distance(
                p.position + sim::Vec3{0, g.floorRayOffset, 0}, g.floorRayMeters, g.floorRayMinNormal);
            if (hit < g.floorRayMeters) floor = std::max(0.0, hit - g.floorRayOffset);
        }
        const auto& loadout = loadouts_[i];
        auto step = sim::ability_before_movement(a, r, now_, actions, move, p, p.grounded,
            p.hitWall, p.wallNormal, floor, loadout.weapon().runSpeed, eye(i), &projectiles());
        kit_weapon(i, step.weapon);
        if (step.healthGain != 0)
            health_[i] = std::clamp(health_[i] + step.healthGain, 0.0, std::max(step.healthCap, health_[i]));
        for (const auto& blast : step.blasts) {
            if (state_.phase != fight) break;
            const auto other = 1 - i;
            const auto pos = stepStart_[other].movement.position;
            const auto& capsule = movement_.capsule();
            const auto dy = std::max(0.0, std::abs(blast.position.y - pos.y) - capsule.halfHeight + capsule.radius);
            const auto d = std::max(0.0, std::hypot(blast.position.x - pos.x, dy,
                blast.position.z - pos.z) - capsule.radius);
            if (d > blast.radius) continue;
            const double u = blast.radius > blast.inner
                ? std::clamp((d - blast.inner) / (blast.radius - blast.inner), 0.0, 1.0) : 0;
            pendingHits_[other].push_back({combat_shot_id(now_), sim::HitZone::body,
                std::lerp(blast.maxDamage, blast.minDamage, u), event_point(pos), event_point(blast.position)});
        }
        if (step.forceCrouch) move.crouch = true;
        if (step.blockJump) move.jump = false;
        sim::MovementModifiers mods{loadout.weapon().runSpeed,
            sim::weapon_movement_ratio(loadout.gun(), loadout.weapon())};
        if (step.runSpeedOverride > 0) mods.weaponRunSpeed = step.runSpeedOverride;
        mods.weaponRunSpeed *= step.runSpeedMultiplier;
        mods.accelMultiplier = step.accelMultiplier;
        mods.frictionMultiplier = step.frictionMultiplier;
        mods.brakingMultiplier = step.brakingMultiplier;
        mods.aboveMaxDecayOverride = step.aboveMaxDecay;
        mods.gravityScale = step.gravityScale;
        mods.forceVelocity = step.forceSlide;
        mods.glide = step.glide;
        mods.blockers = blockers;
        movement_.step(p, move, collision(), mods);
        sim::ability_after_movement(a, r, now_, actions, p, p.hitWall, p.wallNormal, step.events);
        if (a.agent == sim::AgentId::jett) {
            const auto recoil = loadout.gun().shotRecoil;
            sim::step_cloudburst(a.cloudburst, r.jett.cloudburst, r.jett.unlimited, now_,
                actions.cPressed, bits & 1, eye(i), {p.view.yaw + recoil.yaw, p.view.pitch + recoil.pitch},
                movement_.gravity(), projectiles());
        }
        blocked_[i] = step.blockFire || static_cast<std::int64_t>(now_) < a.cloudburst.blockUntil;
    }

    void move_player(std::size_t i)
    {
        auto& p = players_[i];
        const auto& loadout = loadouts_[i];
        const auto& input = moves_[i].input;
        if (mapDoorInteraction_ && doorCollision_ && state_.phase == fight) {
            const auto use = static_cast<std::uint32_t>(sim::MoveButton::use);
            if ((input.buttons & use) && !(previousDoorButtons_[i] & use) && p.movement.ropeIndex < 0) {
                constexpr double radians = 2 * std::numbers::pi / 65536;
                (void)doors_.use(p.movement.position, {input.yaw * radians, input.pitch * radians});
            }
            previousDoorButtons_[i] = input.buttons;
        }
        const bool walking = input.buttons & static_cast<std::uint32_t>(sim::MoveButton::walk);
        const bool crouching = input.buttons & static_cast<std::uint32_t>(sim::MoveButton::crouch);
        const bool grounded = p.movement.grounded;
        // The opponent blocks as a capsule at its position when the tick began, so both seats
        // see the same obstacle and a corpse never blocks.
        std::array<sim::MovementBlocker, 1> blockers;
        std::size_t blockerCount = 0;
        if (const auto& other = stepStart_[1 - i]; other.id != 0 && health_[1 - i] > 0) {
            blockers[blockerCount++] = player_blocker(movement_, other);
        }
        const auto obstacles = std::span<const sim::MovementBlocker>(blockers.data(), blockerCount);
        if (abilities_[i].enabled && !freePlay_ && (state_.phase == fight || survivor_active())) {
            move_kit(i, obstacles);
        } else {
            p = predict_movement(p, input, movement_, collision(),
                loadout.weapon().id, sim::weapon_movement_ratio(loadout.gun(), loadout.weapon()), obstacles);
        }
        if (!grounded && p.movement.grounded) foley(i, FoleyCue::land);
        if (!walking && !crouching && grounded && !p.movement.grounded && p.movement.velocity.y > 0)
            foley(i, FoleyCue::jump);
        // Running cadence from app/site/next/js/OkAdunfX.js:33 @ f74986c.
        const auto speed = std::hypot(p.movement.velocity.x, p.movement.velocity.z);
        const auto run = loadout.weapon().runSpeed;
        const auto walk = .6 * run;
        if (!walking && !crouching && grounded && p.movement.grounded &&
            p.movement.crouchAmount <= .5 && speed >= (walk + run) * .5) {
            stepTime_[i] += sim::tick_seconds;
            if (stepTime_[i] >= .29) {
                stepTime_[i] -= .29;
                foley(i, FoleyCue::footstep);
            }
        } else {
            stepTime_[i] = 0;
        }
    }

    // A counter strafe is opposing movement input held against the previous velocity.
    bool counter_strafing(std::size_t i) const
    {
        const auto& player = players_[i].movement;
        const auto& previous = previousVelocity_[i];
        const auto speed = std::hypot(previous.x, previous.z);
        if (!player.grounded || speed < .5) return false;
        const auto& input = moves_[i].input;
        const auto forward = input.moveAxes[0] / 127.0;
        const auto right = input.moveAxes[1] / 127.0;
        if (std::hypot(forward, right) < .1) return false;
        const auto yaw = player.view.yaw;
        const auto wishX = std::cos(yaw) * right - std::sin(yaw) * forward;
        const auto wishZ = -std::sin(yaw) * right - std::cos(yaw) * forward;
        return wishX * previous.x / speed + wishZ * previous.z / speed < -.25;
    }

    std::optional<sim::WeaponShot> advance_weapon(std::size_t i, bool fire)
    {
        auto input = moves_[i].input;
        if (!fire) {
            input.shotCount = 0;
            input.buttons &= ~alternateButton;
        } else if (!continuing_attack(i)) {
            input.shotCount = 1;
        }
        auto& loadout = loadouts_[i];
        const auto previousReload = loadout.gun().reloadEndTick;
        sim::ShotRandom spread(combat_shot_id(now_));
        if (base_[i]) input.buttons &= ~reloadButton;
        auto shot = loadout.advance(input, players_[i].movement, eye(i), spread,
                                    state_.phase == freeze || blocked_[i]);
        if (base_[i]) {
            auto& a = abilities_[i];
            auto& ammo = a.bladestormActive ? a.blades
                : loadout.weapon().id == rules_->abilities.chamber.headhunterWeapon
                    ? a.headhunterAmmo : a.tourdeforceAmmo;
            ammo = loadout.gun().magazine;
        }
        if (loadout.gun().reloadEndTick > loadout.gun().tick &&
            loadout.gun().reloadEndTick != previousReload)
            foley(i, FoleyCue::reload);
        return shot;
    }

    void abandon_scene(Tick now)
    {
        if (state_.round == 0 || state_.result.round >= state_.round) return;
        now_ = state_.phase == paused ? pausedAt_ : std::max(now, now_);
        conclude(0, DuelEnd::abandoned);
    }

    void conclude(std::uint8_t winner, DuelEnd reason)
    {
        auto& outcome = state_.result;
        outcome = {state_.round, setup_, winner};
        outcome.reason = reason;
        outcome.scene = scene_.id;
        outcome.duration = fightStart_ ? static_cast<std::uint32_t>(now_ - fightStart_) : 0;
        outcome.map = state_.map;
        outcome.mapGeneration = state_.mapGeneration;
        for (std::size_t i = 0; i < roomCapacity; ++i) {
            outcome.damage[i] = static_cast<std::uint16_t>(
                std::clamp(std::lround(damage_[i] * 100), 0L, 65535L));
            outcome.reaction[i] = reaction_[i].value_or(missingReaction);
        }
        outcome.shots = shotStats_;
        state_.votes = 0;
        if (winner != 0) ++state_.score[winner - 1];
        if (state_.sceneLimit > 0 && state_.round >= state_.sceneLimit) sessionWon_ = true;
        if (reason == DuelEnd::abandoned) return;
        if (reason == DuelEnd::elimination) {
            transition(death);
            state_.deathTick = now_;
            state_.nextFreeze = now_ + sceneTransition;
            state_.deadline = now_ + deathPresentation;
        } else {
            transition(result);
            state_.deadline = now_ + (reason == DuelEnd::skipped ? sceneTransition : rules_->resultTicks);
            state_.nextFreeze = state_.deadline;
        }
    }

    std::array<sim::AbilityState, roomCapacity> abilities_{};
    std::array<std::optional<CombatLoadout>, roomCapacity> base_{};
    std::array<std::uint8_t, roomCapacity> buttons_{};
    std::array<bool, roomCapacity> blocked_{};
    DuelMap map_;
    sim::MapDoors doors_;
    bool mapDoorInteraction_ = true;
    std::optional<sim::CollisionWorld> doorCollision_;
    std::optional<sim::ProjectileWorld> doorProjectiles_;
    std::array<std::uint32_t, roomCapacity> previousDoorButtons_{};
    LoadDuelMap loadMap_;
    std::optional<DuelMap> pendingMap_;
    std::string requestedMap_;
    std::uint8_t mapReady_ = 0;
    const sim::MovementRules& movement_;
    std::shared_ptr<const DuelRules> rules_;
    std::shared_ptr<const DuelSceneList> list_;
    std::vector<std::string> deck_;
    std::set<std::string, std::less<>> used_;
    DuelSetup scene_;
    DuelTiming timing_;
    std::mt19937 random_;
    std::string loadoutChoice_;
    bool anyLoadout_ = false;
    std::array<std::string, roomCapacity> seatWeapons_{"vandal", "vandal"};
    std::array<std::string, roomCapacity> boughtWeapons_{};
    std::array<std::uint64_t, roomCapacity> boughtWeaponOwners_{};
    PlayerStates stepStart_{};
    bool freePlay_;
    sim::ActorBody body_;
    std::size_t attacker_{};
    DuelState state_;
    Tick now_ = 0, fightStart_ = 0;
    std::uint16_t setup_ = 0;
    bool sessionWon_ = false;
    bool solo_ = false;
    bool botPeeks_ = false;
    std::future<std::array<DuelSide, roomCapacity>> peeks_; // The search owns copies of its inputs.
    DuelPhase pausedPhase_ = waiting;
    Tick pausedAt_ = 0, pausedRemaining_ = 0;
    std::array<PlayerMove, roomCapacity> moves_;
    PlayerStates players_;
    std::array<std::uint64_t, roomCapacity> previousIds_{};
    std::array<CombatLoadout, roomCapacity> loadouts_;
    std::array<SlotSkins, roomCapacity> skins_;
    std::array<double, roomCapacity> health_{}, armor_{}, damage_{};
    std::array<double, roomCapacity> armorMax_{}, absorb_{}, pool_{};
    std::array<Tick, roomCapacity> hurtAt_{};
    std::array<std::string, roomCapacity> boughtArmor_;
    std::array<Tick, roomCapacity> respawnAt_{};
    std::array<double, roomCapacity> stepTime_{};
    std::array<DuelShotStats, roomCapacity> shotStats_{};
    std::array<sim::Vec3, roomCapacity> previousVelocity_{};
    std::array<std::vector<PendingHit>, roomCapacity> pendingHits_;
    std::vector<EventPayload> events_;
    std::vector<DuelFlag> pendingFlags_;
    std::array<bool, roomCapacity> fired_{};
    std::vector<SmokeInstance> smokes_;
    std::array<std::array<std::int32_t, 2>, roomCapacity> enemyPulse_{};
    std::array<std::optional<Tick>, roomCapacity> firstSight_;
    std::array<SightBlockers, roomCapacity> sightBlockers_{};
    std::array<std::optional<std::uint32_t>, roomCapacity> reaction_;
};

} // namespace

std::unique_ptr<RoomSimulation> make_duel_simulation(
    std::shared_ptr<const MovementMap> map, const sim::MovementRules& movement,
    std::shared_ptr<const DuelRules> rules, std::shared_ptr<const std::vector<DuelSetup>> setups,
    std::uint32_t seed, std::string_view weapon, std::uint16_t sceneLimit)
{
    auto lists = std::make_shared<DuelSceneLists>();
    if (setups) lists->publish(std::make_shared<DuelSceneList>(DuelSceneList{0, *setups}));
    return make_duel_simulation({std::move(map), std::move(lists)}, movement, std::move(rules),
                                seed, weapon, {}, {}, sceneLimit);
}

std::unique_ptr<RoomSimulation> make_duel_simulation(
    DuelMap map, const sim::MovementRules& movement, std::shared_ptr<const DuelRules> rules,
    std::uint32_t seed, std::string_view weapon, std::string_view name, LoadDuelMap load,
    std::uint16_t sceneLimit)
{
    if (!map.movement || !rules || !map.lists || !map.lists->latest()) {
        throw std::invalid_argument("Duel rooms require a map, rules and setups");
    }
    const auto tier = rules->loadoutTiers.find(weapon);
    if (weapon != "any" && !rules->loadoutArmor.contains(weapon) &&
        (tier == rules->loadoutTiers.end() || tier->second.empty())) {
        throw std::invalid_argument("Unknown Duel loadout");
    }
    return std::make_unique<DuelRoom>(std::move(map), movement, rules, seed, weapon,
                                      name, std::move(load), sceneLimit);
}

std::unique_ptr<RoomSimulation> make_pvp_simulation(std::shared_ptr<const MovementMap> map,
    const sim::MovementRules& movement, std::shared_ptr<const DuelRules> rules)
{
    return std::make_unique<DuelRoom>(DuelMap{std::move(map), {}}, movement, std::move(rules),
                                     0, "vandal", "", LoadDuelMap{}, 0, true);
}

} // namespace av::net
