#include "av/net/snapshots.hpp"
#include "av/core/player_name.hpp"
#include "av/net/duel_agents.hpp"
#include "av/net/hit_attachment.hpp"
#include "av_net_codec.h"
#include "engine/render/agents/agent_data.hpp"
#include <nlohmann/json.hpp>
#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <limits>
#include <cstring>
#include <tuple>
#include <vector>

namespace av::net {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(DuelShotStats, fired, hit, counterStrafe, zoneHits)

void to_json(nlohmann::json& json, const DuelResult& result)
{
    json = {{"round", result.round}, {"setup", result.setup}, {"winner", result.winner},
            {"damage", result.damage}, {"reaction", result.reaction}, {"duration", result.duration},
            {"reason", result.reason}, {"scene", result.scene}, {"shots", result.shots},
            {"map", result.map}, {"mapGeneration", result.mapGeneration}};
}

void from_json(const nlohmann::json& json, DuelResult& result)
{
    json.at("round").get_to(result.round);
    json.at("setup").get_to(result.setup);
    json.at("winner").get_to(result.winner);
    json.at("damage").get_to(result.damage);
    json.at("reaction").get_to(result.reaction);
    json.at("duration").get_to(result.duration);
    json.at("reason").get_to(result.reason);
    json.at("scene").get_to(result.scene);
    json.at("shots").get_to(result.shots);
    json.at("map").get_to(result.map);
    json.at("mapGeneration").get_to(result.mapGeneration);
}

namespace {

auto movement_fields(auto& player)
{
    auto& m = player.movement;
    return std::tie(player.id, m.position.x, m.position.y, m.position.z, m.velocity.x,
        m.velocity.y, m.velocity.z, m.view.yaw, m.view.pitch, m.crouchAmount, m.grounded,
        m.stationaryTicks, m.jumpStartY, m.jumpHighY, m.landSlowElapsed, m.landSlowIntensity,
        m.hitTagType, m.hitTagElapsed, m.inKillVolume, m.ropeIndex, m.ropeT, m.ropeTicks,
        m.ropeOffsetX, m.ropeOffsetY, m.ropeOffsetZ, m.ropeSpeed, m.ropePull);
}

auto fields(auto& player)
{
    auto& w = player.weapon;
    return std::tuple_cat(movement_fields(player), std::tie(w.stance, w.slot, w.zoom, w.burst,
        w.magazine, w.ads, w.reload, w.equip, w.zoomLock, w.health, w.armor,
        w.magazines, w.fireAge, w.nominalPhase));
}

template <typename AvStr>
void copy_to_av_str(std::string_view src, AvStr& dst)
{
    const auto n = std::min(src.size(), sizeof(dst.data));
    std::memcpy(dst.data, src.data(), n);
    dst.len = static_cast<std::uint8_t>(n);
}

template <typename AvStr>
std::string from_av_str(const AvStr& src)
{
    const auto n = std::min<std::size_t>(src.len, sizeof(src.data));
    return std::string(reinterpret_cast<const char*>(src.data), n);
}

AvPlayerState to_av_player(const PlayerState& p)
{
    AvPlayerState out{};
    out.id = p.id;
    out.pos[0] = p.movement.position.x;
    out.pos[1] = p.movement.position.y;
    out.pos[2] = p.movement.position.z;
    out.vel[0] = p.movement.velocity.x;
    out.vel[1] = p.movement.velocity.y;
    out.vel[2] = p.movement.velocity.z;
    out.yaw = p.movement.view.yaw;
    out.pitch = p.movement.view.pitch;
    out.crouch_amount = p.movement.crouchAmount;
    out.grounded = p.movement.grounded;
    out.stationary_ticks = p.movement.stationaryTicks;
    out.jump_start_y = p.movement.jumpStartY;
    out.jump_high_y = p.movement.jumpHighY;
    out.land_slow_elapsed = p.movement.landSlowElapsed;
    out.land_slow_intensity = p.movement.landSlowIntensity;
    out.hit_tag_type = p.movement.hitTagType;
    out.hit_tag_elapsed = p.movement.hitTagElapsed;
    out.in_kill_volume = p.movement.inKillVolume;
    out.rope_index = static_cast<std::int16_t>(p.movement.ropeIndex);
    out.rope_t = p.movement.ropeT;
    out.rope_ticks = static_cast<std::uint32_t>(p.movement.ropeTicks);
    out.rope_offset_x = p.movement.ropeOffsetX;
    out.rope_offset_y = p.movement.ropeOffsetY;
    out.rope_offset_z = p.movement.ropeOffsetZ;
    out.rope_speed = p.movement.ropeSpeed;
    out.rope_pull = p.movement.ropePull;
    out.weapon.stance = p.weapon.stance;
    out.weapon.slot = p.weapon.slot;
    out.weapon.zoom = p.weapon.zoom;
    out.weapon.burst = p.weapon.burst;
    out.weapon.magazine = p.weapon.magazine;
    out.weapon.ads = p.weapon.ads;
    out.weapon.reload = p.weapon.reload;
    out.weapon.equip = p.weapon.equip;
    out.weapon.zoom_lock = p.weapon.zoomLock;
    out.weapon.health = p.weapon.health;
    out.weapon.armor = p.weapon.armor;
    out.weapon.magazines = p.weapon.magazines;
    out.weapon.fire_age = p.weapon.fireAge;
    return out;
}

PlayerState from_av_player(const AvPlayerState& p)
{
    PlayerState out;
    out.id = p.id;
    out.movement.position = {p.pos[0], p.pos[1], p.pos[2]};
    out.movement.velocity = {p.vel[0], p.vel[1], p.vel[2]};
    out.movement.view = {p.yaw, p.pitch};
    out.movement.crouchAmount = p.crouch_amount;
    out.movement.grounded = p.grounded;
    out.movement.stationaryTicks = p.stationary_ticks;
    out.movement.jumpStartY = p.jump_start_y;
    out.movement.jumpHighY = p.jump_high_y;
    out.movement.landSlowElapsed = p.land_slow_elapsed;
    out.movement.landSlowIntensity = p.land_slow_intensity;
    out.movement.hitTagType = p.hit_tag_type;
    out.movement.hitTagElapsed = p.hit_tag_elapsed;
    out.movement.inKillVolume = p.in_kill_volume;
    out.movement.ropeIndex = p.rope_index;
    out.movement.ropeT = p.rope_t;
    out.movement.ropeTicks = static_cast<int>(p.rope_ticks);
    out.movement.ropeOffsetX = p.rope_offset_x;
    out.movement.ropeOffsetY = p.rope_offset_y;
    out.movement.ropeOffsetZ = p.rope_offset_z;
    out.movement.ropeSpeed = p.rope_speed;
    out.movement.ropePull = p.rope_pull;
    out.weapon.stance = p.weapon.stance;
    out.weapon.slot = p.weapon.slot;
    out.weapon.zoom = p.weapon.zoom;
    out.weapon.burst = p.weapon.burst;
    out.weapon.magazine = p.weapon.magazine;
    out.weapon.ads = p.weapon.ads;
    out.weapon.reload = p.weapon.reload;
    out.weapon.equip = p.weapon.equip;
    out.weapon.zoomLock = p.weapon.zoom_lock;
    out.weapon.health = p.weapon.health;
    out.weapon.armor = p.weapon.armor;
    out.weapon.magazines = p.weapon.magazines;
    out.weapon.fireAge = p.weapon.fire_age;
    return out;
}

AvSnapshot to_av_snapshot(const Snapshot& s)
{
    AvSnapshot out{};
    out.tick = s.tick;
    out.generation = s.generation;
    out.arena_waiting = s.arenaWaiting;
    out.map_doors = s.mapDoors;
    for (std::size_t i = 0; i < roomCapacity; ++i) {
        // The codec requires empty seats to match PlayerState defaults, including grounded and rope index.
        out.players[i] = s.deathmatchActive && i != 0 ? to_av_player(PlayerState{}) : to_av_player(s.players[i]);
    }
    if (s.duel) {
        out.has_duel = true;
        const auto& d = *s.duel;
        auto& dst = out.duel;
        dst.phase = static_cast<std::uint8_t>(d.phase);
        dst.round = d.round;
        dst.deadline = d.deadline;
        dst.slot = d.slot;
        dst.attacker = d.attacker;
        dst.peek[0] = d.peek[0];
        dst.peek[1] = d.peek[1];
        dst.enemy_pulse[0] = d.enemyPulse[0];
        dst.enemy_pulse[1] = d.enemyPulse[1];
        dst.score[0] = d.score[0];
        dst.score[1] = d.score[1];
        dst.result.round = d.result.round;
        dst.result.setup = d.result.setup;
        dst.result.winner = d.result.winner;
        dst.result.damage[0] = d.result.damage[0];
        dst.result.damage[1] = d.result.damage[1];
        dst.result.reaction[0] = d.result.reaction[0];
        dst.result.reaction[1] = d.result.reaction[1];
        dst.result.duration = d.result.duration;
        dst.result.reason = static_cast<std::uint8_t>(d.result.reason);
        copy_to_av_str(d.result.scene, dst.result.scene);
        for (std::size_t i = 0; i < 2; ++i) {
            dst.result.shots[i].fired = d.result.shots[i].fired;
            dst.result.shots[i].hit = d.result.shots[i].hit;
            dst.result.shots[i].counter_strafe = d.result.shots[i].counterStrafe;
            std::copy_n(d.result.shots[i].zoneHits.begin(), 3, dst.result.shots[i].zone_hits);
        }
        copy_to_av_str(d.result.map, dst.result.map);
        dst.result.map_generation = d.result.mapGeneration;
        dst.paused = d.paused;
        dst.votes = d.votes;
        dst.flags = d.flags;
        dst.map_generation = d.mapGeneration;
        dst.load_id = d.loadId;
        dst.scene_limit = d.sceneLimit;
        dst.death_tick = d.deathTick;
        dst.next_freeze = d.nextFreeze;
        dst.round_clock = d.roundClock;
        copy_to_av_str(d.map, dst.map);
        copy_to_av_str(d.loadingMap, dst.loading_map);
        copy_to_av_str(d.weapon, dst.weapon);
        dst.flag_failures = d.flagFailures;
        dst.any_loadout = d.anyLoadout;
        copy_to_av_str(d.otherWeapon, dst.other_weapon);
        std::copy(d.deathRegion.begin(), d.deathRegion.end(), dst.death_region);
        std::copy(d.deathDamage.begin(), d.deathDamage.end(), dst.death_damage);
        std::copy(d.deathFrom.begin(), d.deathFrom.end(), dst.death_from);
        dst.smoke_count = static_cast<std::uint8_t>(std::min<std::size_t>(d.smokes.size(), 6));
        for (std::size_t i = 0; i < dst.smoke_count; ++i) {
            dst.smokes[i].agent = d.smokes[i].agent;
            std::copy(d.smokes[i].position.begin(), d.smokes[i].position.end(),
                      dst.smokes[i].position);
            dst.smokes[i].form = d.smokes[i].form;
        }
        dst.blind_from = d.blindFrom;
        dst.blind_until = d.blindUntil;
    }
    return out;
}

Snapshot from_av_snapshot(const AvSnapshot& s)
{
    Snapshot out;
    out.tick = s.tick;
    out.generation = s.generation;
    out.arenaWaiting = s.arena_waiting;
    out.mapDoors = s.map_doors;
    for (std::size_t i = 0; i < roomCapacity; ++i) {
        out.players[i] = from_av_player(s.players[i]);
    }
    if (s.has_duel) {
        auto& d = out.duel.emplace();
        const auto& src = s.duel;
        d.phase = static_cast<DuelPhase>(src.phase);
        d.round = src.round;
        d.deadline = src.deadline;
        d.slot = src.slot;
        d.attacker = src.attacker;
        d.peek = {src.peek[0], src.peek[1]};
        d.enemyPulse = {src.enemy_pulse[0], src.enemy_pulse[1]};
        d.score = {src.score[0], src.score[1]};
        d.result.round = src.result.round;
        d.result.setup = src.result.setup;
        d.result.winner = src.result.winner;
        d.result.damage = {src.result.damage[0], src.result.damage[1]};
        d.result.reaction = {src.result.reaction[0], src.result.reaction[1]};
        d.result.duration = src.result.duration;
        d.result.reason = static_cast<DuelEnd>(src.result.reason);
        d.result.scene = from_av_str(src.result.scene);
        for (std::size_t i = 0; i < 2; ++i) {
            d.result.shots[i].fired = src.result.shots[i].fired;
            d.result.shots[i].hit = src.result.shots[i].hit;
            d.result.shots[i].counterStrafe = src.result.shots[i].counter_strafe;
            std::copy_n(src.result.shots[i].zone_hits, 3, d.result.shots[i].zoneHits.begin());
        }
        d.result.map = from_av_str(src.result.map);
        d.result.mapGeneration = src.result.map_generation;
        d.paused = src.paused;
        d.votes = src.votes;
        d.flags = src.flags;
        d.mapGeneration = src.map_generation;
        d.loadId = src.load_id;
        d.sceneLimit = src.scene_limit;
        d.deathTick = src.death_tick;
        d.nextFreeze = src.next_freeze;
        d.roundClock = src.round_clock;
        d.map = from_av_str(src.map);
        d.loadingMap = from_av_str(src.loading_map);
        d.weapon = from_av_str(src.weapon);
        d.flagFailures = src.flag_failures;
        d.anyLoadout = src.any_loadout;
        d.otherWeapon = from_av_str(src.other_weapon);
        std::copy_n(src.death_region, 2, d.deathRegion.begin());
        std::copy_n(src.death_damage, 2, d.deathDamage.begin());
        std::copy_n(src.death_from, 2, d.deathFrom.begin());
        for (std::size_t i = 0; i < std::min<std::size_t>(src.smoke_count, 6); ++i) {
            DuelSmokeState smoke;
            smoke.agent = src.smokes[i].agent;
            std::copy_n(src.smokes[i].position, 3, smoke.position.begin());
            smoke.form = src.smokes[i].form;
            d.smokes.push_back(smoke);
        }
        d.blindFrom = src.blind_from;
        d.blindUntil = src.blind_until;
    }
    return out;
}

AvRoomEvent to_av_event(const RoomEvent& e)
{
    AvRoomEvent out{};
    out.id = e.id;
    out.tick = e.tick;
    out.expiry = e.expiry;
    out.generation = e.generation;
    std::visit([&](const auto& p) {
        using T = std::decay_t<decltype(p)>;
        if constexpr (std::same_as<T, ShotEvent>) {
            out.kind = 0;
            out.payload.shot.shot = p.shot;
            out.payload.shot.shooter = p.shooter;
            out.payload.shot.slot = p.slot;
            std::copy_n(p.origin.begin(), 3, out.payload.shot.origin);
            std::copy_n(p.direction.begin(), 3, out.payload.shot.direction);
            std::copy_n(p.impact.begin(), 3, out.payload.shot.impact);
            std::copy_n(p.normal.begin(), 3, out.payload.shot.normal);
            out.payload.shot.surface = p.surface;
            out.payload.shot.contact = p.contact;
            out.payload.shot.contact_only = p.contactOnly;
        } else if constexpr (std::same_as<T, HitEvent>) {
            out.kind = 1;
            out.payload.hit.shot = p.shot;
            out.payload.hit.shooter = p.shooter;
            out.payload.hit.victim = p.victim;
            out.payload.hit.zone = p.zone;
            out.payload.hit.damage = p.damage;
            out.payload.hit.absorbed = p.absorbed;
            std::copy_n(p.point.begin(), 3, out.payload.hit.point);
            std::copy_n(p.origin.begin(), 3, out.payload.hit.origin);
        } else if constexpr (std::same_as<T, KillEvent>) {
            out.kind = 2;
            out.payload.kill.killer = p.killer;
            out.payload.kill.victim = p.victim;
            out.payload.kill.health = p.health;
            out.payload.kill.armor = p.armor;
            out.payload.kill.headshot = p.headshot;
            copy_to_av_str(p.weapon, out.payload.kill.weapon);
            copy_to_av_str(p.skin, out.payload.kill.skin);
        } else if constexpr (std::same_as<T, PhaseEvent>) {
            out.kind = 3;
            out.payload.phase = static_cast<std::uint8_t>(p.phase);
        } else if constexpr (std::same_as<T, PauseEvent>) {
            out.kind = 4;
            out.payload.paused = p.paused;
        } else if constexpr (std::same_as<T, VoteEvent>) {
            out.kind = 5;
            out.payload.vote_seats = p.seats;
        } else if constexpr (std::same_as<T, FlagEvent>) {
            out.kind = 6;
            out.payload.flag.seats = p.seats;
            copy_to_av_str(p.scene, out.payload.flag.scene);
        } else if constexpr (std::same_as<T, FoleyEvent>) {
            out.kind = 7;
            out.payload.foley.seat = p.seat;
            out.payload.foley.cue = static_cast<std::uint8_t>(p.cue);
            std::copy_n(p.position.begin(), 3, out.payload.foley.position);
        } else if constexpr (std::same_as<T, SkinsEvent>) {
            out.kind = 8;
            out.payload.skins.seat = p.seat;
            for (std::size_t i = 0; i < p.skins.size(); ++i) {
                copy_to_av_str(p.skins[i], out.payload.skins.skins[i]);
            }
        }
    }, e.payload);
    return out;
}

RoomEvent from_av_event(const AvRoomEvent& e)
{
    RoomEvent out;
    out.id = e.id;
    out.tick = e.tick;
    out.expiry = e.expiry;
    out.generation = e.generation;
    switch (e.kind) {
    case 0: {
        const auto& s = e.payload.shot;
        out.payload = ShotEvent{
            s.shot, s.shooter, s.slot,
            {s.origin[0], s.origin[1], s.origin[2]},
            {s.direction[0], s.direction[1], s.direction[2]},
            {s.impact[0], s.impact[1], s.impact[2]},
            {s.normal[0], s.normal[1], s.normal[2]},
            s.surface, s.contact, s.contact_only
        };
        break;
    }
    case 1: {
        const auto& h = e.payload.hit;
        out.payload = HitEvent{
            h.shot, h.shooter, h.victim, h.zone, h.damage, h.absorbed,
            {h.point[0], h.point[1], h.point[2]},
            {h.origin[0], h.origin[1], h.origin[2]}
        };
        break;
    }
    case 2: {
        const auto& k = e.payload.kill;
        out.payload = KillEvent{
            k.killer, k.victim, k.health, k.armor, k.headshot,
            from_av_str(k.weapon), from_av_str(k.skin)
        };
        break;
    }
    case 3:
        out.payload = PhaseEvent{static_cast<DuelPhase>(e.payload.phase)};
        break;
    case 4:
        out.payload = PauseEvent{e.payload.paused};
        break;
    case 5:
        out.payload = VoteEvent{e.payload.vote_seats};
        break;
    case 6:
        out.payload = FlagEvent{e.payload.flag.seats, from_av_str(e.payload.flag.scene)};
        break;
    case 7: {
        const auto& f = e.payload.foley;
        out.payload = FoleyEvent{
            f.seat, static_cast<FoleyCue>(f.cue),
            {f.position[0], f.position[1], f.position[2]}
        };
        break;
    }
    case 8: {
        const auto& s = e.payload.skins;
        out.payload = SkinsEvent{
            s.seat,
            {from_av_str(s.skins[0]), from_av_str(s.skins[1]), from_av_str(s.skins[2]),
             from_av_str(s.skins[3])}
        };
        break;
    }
    }
    return out;
}

bool lookup_history_snapshot(const void* ctx, std::uint64_t sequence, AvSnapshot* out)
{
    const auto* history = static_cast<const SnapshotHistory*>(ctx);
    const auto* found = history->find(sequence);
    if (!found) {
        return false;
    }
    *out = to_av_snapshot(*found);
    return true;
}

} // namespace

bool PlayerState::operator==(const PlayerState& other) const
{
    return fields(*this) == fields(other);
}

bool PlayerState::same_movement(const PlayerState& other) const
{
    return movement_fields(*this) == movement_fields(other);
}

void SnapshotHistory::save(std::uint64_t sequence, const Snapshot& snapshot)
{
    if (entries_.empty()) entries_.resize(snapshotHistory);
    auto& entry = entries_[sequence % snapshotHistory];
    entry = {sequence, snapshot};
    // Rewind must use the rounded roster coordinates the shooter received.
    for (auto& row : entry.snapshot.deathmatch)
        row.player.movement = deathmatch_snapshot_movement(row.player.movement);
}

const Snapshot* SnapshotHistory::find(std::uint64_t sequence) const
{
    if (sequence == 0 || entries_.empty()) return nullptr;
    const auto& entry = entries_[sequence % snapshotHistory];
    return sequence == entry.sequence ? &entry.snapshot : nullptr;
}

// DM sends the local player's exact prediction state through the ordinary codec.
// Keep the original wire format for smaller rooms. Compress oversized DM snapshots
// before sealing so a full roster still fits the same datagram without dropping poses.
static constexpr std::string_view dmMarker = "AVDMPOSE";
static constexpr std::string_view dmPresentationMarker = "AVDMV1";
// Deathmatch layout block (connect level 14): one kind byte, then the play area boundary or the wall state.
static constexpr std::string_view dmLayoutMarker = "AVDL1";
static constexpr std::uint8_t dmLayoutBoundary = 1, dmLayoutWalls = 2;
static constexpr std::size_t dmBoundaryBytes = dmLayoutMarker.size() + 1 + 4 * sizeof(std::uint32_t);
static constexpr std::size_t maxDmPresentationBytes = dmPresentationMarker.size() + 8 + 1 +
    (maxDeathmatchPlayers - 1) * (1 + 15 + 3 + maxEventIdentity + 2 * maxSkinIdentity);
static constexpr std::string_view dmNamesMarker = "AVDMN1";
static constexpr std::size_t maxDmNamesBytes = dmNamesMarker.size() + 1 + maxDeathmatchPlayers * (1 + maxDmPlayerName + 2);
static constexpr std::string_view dmAssistMarker = "AVDA1";
static constexpr std::size_t maxDmAssistBytes = dmAssistMarker.size() + sizeof(std::uint32_t) +
    maxDeathmatchPlayers * sizeof(std::uint16_t);

static std::string dm_assist_scores(const Snapshot& snapshot)
{
    std::uint32_t mask = snapshot.deathmatchAssists ? 1 : 0;
    for (std::size_t i = 0; i < snapshot.deathmatch.size(); ++i)
        if (snapshot.deathmatch[i].assists) mask |= 1u << (i + 1);
    if (!mask) return {};
    Writer out;
    out.data.append(dmAssistMarker);
    out.put(mask);
    if (snapshot.deathmatchAssists) out.put(snapshot.deathmatchAssists);
    for (const auto& row : snapshot.deathmatch)
        if (row.assists) out.put(row.assists);
    return std::move(out.data);
}

static bool read_dm_assist_scores(Reader& body, bool dm, std::vector<DeathmatchPlayer>& roster,
                                  std::uint16_t& local)
{
    if (!body.rest.starts_with(dmAssistMarker)) return true;
    if (!dm) return false;
    body.rest.remove_prefix(dmAssistMarker.size());
    std::uint32_t mask{};
    if (!body.get(mask) || !mask || mask >> (roster.size() + 1)) return false;
    if ((mask & 1) && (!body.get(local) || !local)) return false;
    for (std::size_t i = 0; i < roster.size(); ++i)
        if ((mask & (1u << (i + 1))) && (!body.get(roster[i].assists) || !roster[i].assists)) return false;
    return true;
}

static constexpr std::string_view compressedDM = "AVDMZIP1";
static std::int16_t deathmatch_cm(double value)
{
    return static_cast<std::int16_t>(std::clamp(std::lround(value * 100), -32768L, 32767L));
}

static std::uint16_t deathmatch_yaw(double yaw)
{
    return static_cast<std::uint16_t>(std::lround(yaw * 32768 / std::numbers::pi));
}

static std::uint8_t deathmatch_crouch(double crouch)
{
    return static_cast<std::uint8_t>(std::lround(crouch * 255));
}

sim::PlayerState deathmatch_snapshot_movement(const sim::PlayerState& movement)
{
    auto m = movement;
    for (auto* v : {&m.position.x, &m.position.y, &m.position.z, &m.velocity.x, &m.velocity.y, &m.velocity.z})
        *v = deathmatch_cm(*v) / 100.0;
    m.view.yaw = deathmatch_yaw(m.view.yaw) * std::numbers::pi / 32768;
    m.view.pitch = std::lround(m.view.pitch * 32768 / std::numbers::pi) * std::numbers::pi / 32768;
    m.crouchAmount = deathmatch_crouch(m.crouchAmount) / 255.0;
    return m;
}

static std::string deathmatch_poses(const Snapshot& snapshot)
{
    if (!snapshot.deathmatchActive) return {};
    if (snapshot.deathmatch.size() >= maxDeathmatchPlayers)
        throw std::invalid_argument("Too many deathmatch players");
    Writer out;
    out.data.append(dmMarker);
    out.put(static_cast<std::uint8_t>(snapshot.deathmatch.size() | (snapshot.protectedSpawn ? 128 : 0)));
    for (const auto& entry : snapshot.deathmatch) {
        const auto& m = entry.player.movement;
        out.put(entry.player.id);
        out.put(entry.life);
        out.put(entry.kills);
        out.put(entry.deaths);
        out.put(entry.player.weapon.health);
        for (auto v : {m.position.x, m.position.y, m.position.z, m.velocity.x, m.velocity.y, m.velocity.z})
            out.put(deathmatch_cm(v));
        out.put(deathmatch_yaw(m.view.yaw));
        out.put(static_cast<std::int16_t>(std::lround(m.view.pitch * 32768 / std::numbers::pi)));
        out.put(deathmatch_crouch(m.crouchAmount));
        out.put(static_cast<std::uint8_t>(entry.bot | (entry.protectedSpawn << 1) | (m.grounded << 2)));
    }
    return std::move(out.data);
}


std::string_view deathmatch_bot_model(std::uint64_t actor)
{
    const auto index = UINT64_MAX - actor;
    if (index >= maxDeathmatchPlayers) return {};
    static const auto models = [] {
        std::array<std::string, maxDeathmatchPlayers> result;
        for (std::size_t i = 0; i < result.size(); ++i)
            result[i] = duel_look(duel_agents[1 + i % (duel_agents.size() - 1)].id, 0);
        return result;
    }();
    return models[index];
}

void keep_deathmatch_looks(Snapshot& snapshot, const Snapshot& previous)
{
    if (snapshot.generation != previous.generation) return;
    for (auto& row : snapshot.deathmatch) {
        if (row.presentation) continue;
        const auto known = std::ranges::find(previous.deathmatch, row.player.id,
            [](const auto& old) { return old.player.id; });
        if (known != previous.deathmatch.end()) row.presentation = known->presentation;
    }
}

static const DeathmatchPlayer* dm_previous(const Snapshot* previous, const DeathmatchPlayer& row)
{
    if (!previous) return nullptr;
    const auto it = std::ranges::find_if(previous->deathmatch, [&](const auto& old) {
        return old.player.id == row.player.id && old.life == row.life && dm_presentation_valid(old);
    });
    return it == previous->deathmatch.end() ? nullptr : &*it;
}

static std::string dm_presentation_block(const Snapshot& snapshot, std::uint64_t baseline,
                                          const SnapshotHistory& history)
{
    if (!snapshot.deathmatchActive || std::ranges::none_of(snapshot.deathmatch,
            [](const auto& player) { return player.presentation.has_value(); })) return {};
    const auto* previous = history.find(baseline);
    if (previous && previous->generation != snapshot.generation) previous = nullptr;
    Writer out;
    out.data.append(dmPresentationMarker);
    out.put(previous ? baseline : std::uint64_t{});
    out.put(static_cast<std::uint8_t>(snapshot.deathmatch.size()));
    const auto string = [&](std::string_view value) {
        out.put(static_cast<std::uint8_t>(value.size()));
        out.data.append(value);
    };
    for (const auto& row : snapshot.deathmatch) {
        const auto& w = row.player.weapon;
        const auto& look = row.presentation;
        if (!dm_presentation_valid(row)) {
            out.put<std::uint8_t>(0);
            continue;
        }
        const auto* before = dm_previous(previous, row);
        const bool same = before && before->player.weapon.slot == w.slot &&
            before->presentation == look;
        out.put<std::uint8_t>(same ? 2 : 1);
        out.put(w.slot);
        out.put(w.zoom);
        out.put(w.burst);
        out.put(w.ads);
        out.put(w.reload);
        out.put(w.equip);
        out.put(w.fireAge);
        out.put(w.stance);
        if (!same) {
            string(look->weapon);
            string(look->skin);
            string(look->model);
        }
    }
    return std::move(out.data);
}

static std::string dm_names_block(const Snapshot& snapshot)
{
    if (!snapshot.deathmatchActive || snapshot.deathmatch.empty()) return {};
    Writer out;
    out.data.append(dmNamesMarker);
    out.put(static_cast<std::uint8_t>(snapshot.deathmatch.size()));
    for (const auto& row : snapshot.deathmatch) {
        const std::string_view name = row.presentation ? std::string_view(row.presentation->name) : std::string_view{};
        const auto prefix = name.substr(0, av::player_name_prefix(name, maxDmPlayerName));
        const auto len = static_cast<std::uint8_t>(av::valid_player_name(prefix) ? prefix.size() : 0);
        out.put(len);
        out.data.append(prefix.substr(0, len));
        const std::uint16_t ping = row.pingMs ? std::min<std::uint16_t>(*row.pingMs, 65534) : std::uint16_t{65535};
        out.put(ping);
    }
    return std::move(out.data);
}

static bool read_dm_presentation(Reader& body, std::vector<DeathmatchPlayer>& roster,
                                 const SnapshotHistory& history, const Snapshot*& previous)
{
    body.rest.remove_prefix(dmPresentationMarker.size());
    std::uint64_t baseline;
    std::uint8_t count;
    if (!body.get(baseline) || !body.get(count) || count != roster.size()) return false;
    previous = baseline ? history.find(baseline) : nullptr;
    if (baseline && !previous) return false;
    const auto string = [&](std::string& value, std::size_t limit, bool model = false) {
        std::uint8_t size;
        if (!body.get(size) || size > body.rest.size()) return false;
        const auto text = body.rest.substr(0, size);
        if (!valid_dm_identity(text, limit, model)) return false;
        value = text;
        body.rest.remove_prefix(size);
        return true;
    };
    for (auto& row : roster) {
        if (!row.life || std::ranges::count(roster, row.player.id,
                [](const auto& candidate) { return candidate.player.id; }) != 1) return false;
        std::uint8_t flags;
        if (!body.get(flags) || flags > 2) return false;
        if (!flags) continue;
        auto& w = row.player.weapon;
        if (!body.get(w.slot) || !w.slot || w.slot > 3 ||
            !body.get(w.zoom) || !body.get(w.burst) || !body.get(w.ads) ||
            !body.get(w.reload) || !body.get(w.equip) || !body.get(w.fireAge) ||
            !body.get(w.stance)) return false;
        if (flags == 2) {
            const auto* before = dm_previous(previous, row);
            if (!before || before->player.weapon.slot != w.slot) return false;
            row.presentation = before->presentation;
        } else {
            auto& look = row.presentation.emplace();
            if (!string(look.weapon, maxEventIdentity) || look.weapon.empty() ||
                !string(look.skin, maxSkinIdentity) || !string(look.model, maxSkinIdentity, true))
                return false;
        }
    }
    return true;
}

static bool read_dm_names(Reader& body, std::vector<DeathmatchPlayer>& roster)
{
    body.rest.remove_prefix(dmNamesMarker.size());
    std::uint8_t count = 0;
    if (!body.get(count) || count != roster.size()) return false;
    for (auto& row : roster) {
        std::uint8_t len = 0;
        if (!body.get(len) || len > maxDmPlayerName || len > body.rest.size()) return false;
        const auto name = body.rest.substr(0, len);
        if (len && !av::valid_player_name(name)) return false;
        if (row.presentation) row.presentation->name = name;
        body.rest.remove_prefix(len);
        std::uint16_t ping = 65535;
        if (!body.get(ping)) return false;
        if (ping < 65535) row.pingMs = ping;
    }
    return true;
}

struct TurnCodec {
    static constexpr double angleScale = 32768.0 / std::numbers::pi;
    static constexpr double timerScale = 8192;
    static constexpr double unitScale = 65535;
    static constexpr unsigned stepFlag = 32, fadeFlag = 64;
    static constexpr std::size_t maxRowBytes = 19;

    static std::uint16_t quantize(double value, double scale)
    {
        return static_cast<std::uint16_t>(std::lround(std::clamp(value * scale, 0.0, 65535.0)));
    }

    static void put_step(Writer& out, const agents::TurnStep& step)
    {
        const auto angle = quantize(step.angle, angleScale);
        out.put<std::int16_t>(static_cast<std::int16_t>(step.direction * angle));
        out.put(quantize(step.phase, unitScale));
    }

    static bool get_step(Reader& in, agents::TurnStep& step)
    {
        std::int16_t angle;
        std::uint16_t phase;
        if (!in.get(angle) || !in.get(phase)) return false;
        const int magnitude = std::abs(int(angle));
        if (magnitude < 8192 || magnitude > 16384) return false;
        step = {angle < 0 ? -1 : 1, float(magnitude / angleScale), float(phase / unitScale)};
        return true;
    }

    static void put(Writer& out, std::uint8_t index, const agents::PlantedTurn& turn)
    {
        const bool stepping = turn.step.direction != 0;
        const bool fading = turn.fade_left_ > 0;
        out.put<std::uint8_t>(index | (stepping ? stepFlag : 0) | (fading ? fadeFlag : 0));
        out.put(static_cast<std::uint16_t>(std::lround(turn.heading * angleScale)));
        if (stepping) {
            put_step(out, turn.step);
            out.put(quantize(turn.elapsed_, timerScale));
        }
        if (fading) {
            put_step(out, turn.outgoing);
            out.put(quantize(turn.outgoing_weight, unitScale));
            out.put(std::max<std::uint16_t>(1, quantize(turn.fade_left_, timerScale)));
            out.put(std::max<std::uint16_t>(1, quantize(turn.fade_duration_, timerScale)));
        }
    }

    static bool get(Reader& in, std::uint8_t& index, agents::PlantedTurn& turn)
    {
        std::uint8_t flags;
        std::uint16_t heading;
        if (!in.get(flags) || flags >= 128 || !in.get(heading)) return false;
        index = flags & 31;
        turn.heading = float(heading / angleScale);
        if (flags & stepFlag) {
            std::uint16_t elapsed;
            if (!get_step(in, turn.step) || !in.get(elapsed)) return false;
            turn.elapsed_ = elapsed / timerScale;
        }
        if (flags & fadeFlag) {
            std::uint16_t weight, left, duration;
            if (!get_step(in, turn.outgoing) || !in.get(weight) || !in.get(left) || !in.get(duration)
                || !left || !duration || left > duration) return false;
            turn.outgoing_weight = float(weight / unitScale);
            turn.fade_left_ = left / timerScale;
            turn.fade_duration_ = duration / timerScale;
        }
        // Integer fields have no NaN or infinity representations.
        return true;
    }
};

agents::PlantedTurn snapshot_turn(const agents::PlantedTurn& turn)
{
    Writer bytes;
    TurnCodec::put(bytes, 0, turn);
    Reader reader(bytes.data);
    agents::PlantedTurn result;
    std::uint8_t index;
    if (!TurnCodec::get(reader, index, result))
        throw std::logic_error("Invalid authoritative planted turn");
    return result;
}

const agents::PlantedTurn* Snapshot::turn_for(std::uint64_t id) const
{
    if (!turns) return nullptr;
    const auto found = std::ranges::find(*turns, id, &SnapshotTurn::id);
    return found == turns->end() ? nullptr : &found->state;
}

static constexpr std::string_view turnMarker = "AVTURN23";
static constexpr std::string_view bodyMarker = "AVBODY";
static constexpr std::string_view eventWeaponMarker = "AVWEAPON";
static constexpr std::string_view cadenceMarker = "AVFC1";
static constexpr std::size_t maxCadenceBytes = cadenceMarker.size() + 1 + roomCapacity * sizeof(std::uint32_t);
static constexpr std::string_view neonMarker = "AVNEON1";
static constexpr std::string_view observedMarker = "AVOBS1";
static constexpr std::string_view doorDamageMarker = "AVDR1";

static std::string neon_block(const sim::NeonPrediction& state)
{
    Writer out;
    out.data.append(neonMarker);
    out.put(state.actor);
    out.put(state.buttons);
    out.put(static_cast<std::uint8_t>((state.highGear ? 1u : 0u) | (state.crouchHeld ? 2u : 0u)
        | (state.groundLast ? 4u : 0u)));
    out.put(static_cast<std::uint8_t>(state.fuel.mode()));
    out.put(static_cast<std::uint16_t>(state.fuel.units()));
    for (auto tick : {state.highGearAt, state.highGearOff, state.highGearAwayAt, state.slideAt,
                      state.slideBuffer, state.jumpAt, state.landAt, state.crouchAt}) out.put(tick);
    out.put(std::bit_cast<std::uint64_t>(state.slideDirX));
    out.put(std::bit_cast<std::uint64_t>(state.slideDirZ));
    return out.data;
}

static std::optional<sim::NeonPrediction> read_neon_block(Reader& in)
{
    sim::NeonPrediction state;
    std::uint8_t flags{}, mode{};
    std::uint16_t units{};
    if (!in.get(state.actor) || !state.actor || !in.get(state.buttons) || state.buttons > 127
        || !in.get(flags) || flags > 7 || !in.get(mode) || mode > 1 || !in.get(units)) return std::nullopt;
    const auto fuel = sim::NeonFuel::from_units(static_cast<sim::NeonFuel::Mode>(mode), units);
    if (!fuel) return std::nullopt;
    state.fuel = *fuel;
    state.highGear = flags & 1;
    state.crouchHeld = flags & 2;
    state.groundLast = flags & 4;
    for (auto* tick : {&state.highGearAt, &state.highGearOff, &state.highGearAwayAt, &state.slideAt,
                       &state.slideBuffer, &state.jumpAt, &state.landAt, &state.crouchAt})
        if (!in.get(*tick) || *tick < -1) return std::nullopt;
    std::uint64_t x{}, z{};
    if (!in.get(x) || !in.get(z)) return std::nullopt;
    state.slideDirX = std::bit_cast<double>(x);
    state.slideDirZ = std::bit_cast<double>(z);
    if (!std::isfinite(state.slideDirX) || !std::isfinite(state.slideDirZ)
        || std::abs(state.slideDirX) > 1.00001 || std::abs(state.slideDirZ) > 1.00001)
        return std::nullopt;
    return state;
}

static bool valid_neon_at(const sim::NeonPrediction& state, const Snapshot& snapshot)
{
    if (!snapshot.duel || snapshot.duel->slot >= roomCapacity || snapshot.deathmatchActive ||
        snapshot.players[snapshot.duel->slot].id != state.actor ||
        snapshot.tick > static_cast<Tick>(std::numeric_limits<std::int64_t>::max() - 10 * tickRate))
        return false;
    const auto now = static_cast<std::int64_t>(snapshot.tick);
    if (state.highGearAt < 0 || state.highGearAwayAt < 0 ||
        state.highGearAt > now || state.highGearAwayAt > now ||
        state.highGearOff > now + 10 * tickRate) return false;
    for (const auto tick : {state.slideAt, state.slideBuffer, state.jumpAt, state.landAt, state.crouchAt})
        if (tick > now) return false;
    return true;
}
static constexpr std::size_t maxEventWeaponBytes =
    eventWeaponMarker.size() + 1 + maxEventsPerSnapshot * (1 + maxEventIdentity);

template<class Payload>
static auto event_weapon(Payload& payload) -> decltype(&std::get<FoleyEvent>(payload).weapon)
{
    if (auto* shot = std::get_if<ShotEvent>(&payload)) return &shot->fireSound;
    if (auto* hit = std::get_if<HitEvent>(&payload)) return &hit->weapon;
    if (auto* foley = std::get_if<FoleyEvent>(&payload)) return &foley->weapon;
    return nullptr;
}

static bool valid_event_weapon(std::string_view weapon)
{
    return weapon.size() <= maxEventIdentity &&
        weapon.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-") == weapon.npos;
}

static void append_event_weapons(std::string& out, std::span<const RoomEvent> events)
{
    const auto begin = out.size();
    out += eventWeaponMarker;
    out.push_back(static_cast<char>(events.size()));
    bool any = false;
    for (const auto& event : events) {
        const auto* weapon = event_weapon(event.payload);
        const auto size = weapon && valid_event_weapon(*weapon) ? weapon->size() : 0;
        out.push_back(static_cast<char>(size));
        if (size) {
            out += *weapon;
            any = true;
        }
    }
    if (!any) out.resize(begin);
}
// Optional negotiated C++ extension alongside the Rust event payload. Each
// row is bound to the encoded event index, not the shot id (multi-pellet).
static constexpr std::string_view hitAnchorMarker = "AVHT1";
static constexpr std::size_t hitAnchorRowBytes = 25;
static constexpr std::size_t maxEventHitAnchorBytes =
    hitAnchorMarker.size() + 1 + maxEventsPerSnapshot * hitAnchorRowBytes;

static void append_hit_anchors(std::string& out, std::span<const RoomEvent> events,
                               std::size_t budget)
{
    if (budget < hitAnchorMarker.size() + 1 + hitAnchorRowBytes) return;
    const auto capacity = (budget - hitAnchorMarker.size() - 1) / hitAnchorRowBytes;
    Writer block;
    std::uint8_t count = 0;
    for (std::size_t i = 0; i < events.size() && count < capacity; ++i) {
        const auto* hit = std::get_if<HitEvent>(&events[i].payload);
        if (!hit || !hit->anchor || !valid_hit_anchor(*hit->anchor)) continue;
        const auto& anchor = *hit->anchor;
        block.put(static_cast<std::uint8_t>(i));
        block.put(anchor.player);
        block.put(anchor.life);
        block.put(anchor.mapGeneration);
        block.put(anchor.shape);
        block.put(anchor.kind);
        for (auto mm : anchor.localMm) block.put(mm);
        ++count;
    }
    if (!count) return;
    out += hitAnchorMarker;
    out.push_back(static_cast<char>(count));
    out += block.data;
}

static bool read_hit_anchors(Reader& body,
    std::array<std::optional<HitAnchorMetadata>, maxEventsPerSnapshot>& anchors)
{
    if (!body.rest.starts_with(hitAnchorMarker)) return true;
    body.rest.remove_prefix(hitAnchorMarker.size());
    std::uint8_t count{};
    if (!body.get(count) || !count || count > anchors.size()) return false;
    for (unsigned i = 0; i < count; ++i) {
        std::uint8_t index{};
        HitAnchorMetadata anchor;
        if (!body.get(index) || index >= anchors.size() || anchors[index] ||
            !body.get(anchor.player) || !body.get(anchor.life) ||
            !body.get(anchor.mapGeneration) || !body.get(anchor.shape) || !body.get(anchor.kind))
            return false;
        for (auto& mm : anchor.localMm) if (!body.get(mm)) return false;
        if (!valid_hit_anchor(anchor)) return false;
        anchors[index] = anchor;
    }
    return true;
}

static constexpr std::string_view foleyMetaMarker = "AVFL1";
static constexpr std::size_t foleyMetaRowHeaderBytes =
    4 * sizeof(std::uint8_t) + sizeof(std::uint64_t) + 2 * sizeof(std::uint32_t);
static constexpr std::size_t maxEventFoleyMetaBytes =
    foleyMetaMarker.size() + 1 + maxEventsPerSnapshot * (foleyMetaRowHeaderBytes + maxEventIdentity);

static bool valid_foley_metadata(const FoleyMetadata& meta)
{
    return static_cast<std::uint8_t>(meta.gait) <= static_cast<std::uint8_t>(FoleyGait::land) &&
        valid_event_weapon(meta.agentId);
}

static void append_foley_metadata(std::string& out, std::span<const RoomEvent> events,
                                  std::size_t budget)
{
    if (budget <= foleyMetaMarker.size() + 1) return;
    const auto dataBudget = budget - foleyMetaMarker.size() - 1;
    Writer block;
    std::uint8_t count = 0;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto* foley = std::get_if<FoleyEvent>(&events[i].payload);
        if (!foley || !foley->meta || !valid_foley_metadata(*foley->meta)) continue;
        const auto& meta = *foley->meta;
        const auto rowBytes = foleyMetaRowHeaderBytes + meta.agentId.size();
        if (block.data.size() + rowBytes > dataBudget) break;
        block.put(static_cast<std::uint8_t>(i));
        block.put(meta.actorId);
        block.put(meta.eventSeq);
        block.put(meta.life);
        block.put(meta.surface);
        block.put(static_cast<std::uint8_t>(meta.gait));
        block.put(static_cast<std::uint8_t>(meta.agentId.size()));
        block.data += meta.agentId;
        ++count;
    }
    if (!count) return;
    out += foleyMetaMarker;
    out.push_back(static_cast<char>(count));
    out += block.data;
}

static bool read_foley_metadata(Reader& body,
    std::array<std::optional<FoleyMetadata>, maxEventsPerSnapshot>& entries)
{
    if (!body.rest.starts_with(foleyMetaMarker)) return true;
    body.rest.remove_prefix(foleyMetaMarker.size());
    std::uint8_t count{};
    if (!body.get(count) || !count || count > entries.size()) return false;
    for (unsigned i = 0; i < count; ++i) {
        std::uint8_t index{}, gait{}, agentLen{};
        FoleyMetadata meta;
        if (!body.get(index) || index >= entries.size() || entries[index] ||
            !body.get(meta.actorId) || !body.get(meta.eventSeq) || !body.get(meta.life) || !body.get(meta.surface) ||
            !body.get(gait) || !body.get(agentLen) || agentLen > body.rest.size())
            return false;
        meta.gait = static_cast<FoleyGait>(gait);
        meta.agentId = std::string(body.rest.substr(0, agentLen));
        body.rest.remove_prefix(agentLen);
        if (!valid_foley_metadata(meta)) return false;
        entries[index] = std::move(meta);
    }
    return true;
}

static constexpr std::string_view shotActorMarker = "AVSA1";
static constexpr std::size_t shotActorRowBytes =
    sizeof(std::uint8_t) + sizeof(std::uint64_t) + sizeof(std::uint32_t);
static constexpr std::size_t maxEventShotActorBytes =
    shotActorMarker.size() + 1 + maxEventsPerSnapshot * shotActorRowBytes;

static void append_shot_actors(std::string& out, std::span<const RoomEvent> events)
{
    Writer block;
    std::uint8_t count = 0;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto* shot = std::get_if<ShotEvent>(&events[i].payload);
        if (!shot || !shot->actorId) continue;
        block.put(static_cast<std::uint8_t>(i));
        block.put(shot->actorId);
        block.put(shot->actorLife);
        ++count;
    }
    if (!count) return;
    out += shotActorMarker;
    out.push_back(static_cast<char>(count));
    out += block.data;
}

struct ShotActor {
    std::uint64_t id = 0;
    std::uint32_t life = 0;
};

static bool read_shot_actors(Reader& body, std::array<ShotActor, maxEventsPerSnapshot>& actors)
{
    if (!body.rest.starts_with(shotActorMarker)) return true;
    body.rest.remove_prefix(shotActorMarker.size());
    std::uint8_t count{};
    if (!body.get(count) || !count || count > actors.size()) return false;
    for (unsigned i = 0; i < count; ++i) {
        std::uint8_t index{};
        ShotActor actor;
        if (!body.get(index) || index >= actors.size() || actors[index].id ||
            !body.get(actor.id) || !actor.id || !body.get(actor.life)) return false;
        actors[index] = actor;
    }
    return true;
}

static constexpr std::string_view dmKillMarker = "AVDK1";
static constexpr std::size_t maxDmKillBytes =
    dmKillMarker.size() + 1 + maxEventsPerSnapshot * (21 + 2 * maxSkinIdentity + maxKillAssisters * sizeof(std::uint64_t));

static void append_dm_kill_actors(std::string& out, std::span<const RoomEvent> events)
{
    Writer block;
    std::uint8_t count = 0;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto* kill = std::get_if<KillEvent>(&events[i].payload);
        if (!kill || !kill->deathmatch) continue;
        const auto& dm = *kill->deathmatch;
        block.put(static_cast<std::uint8_t>(i));
        block.put(dm.killer);
        block.put(dm.victim);
        const auto assisters = std::ranges::count_if(dm.assisters, [](auto id) { return id != 0; });
        block.put(static_cast<std::uint8_t>((dm.killerBot ? 1 : 0) |
            (dm.victimBot ? 2 : 0) | (dm.wallbang ? 4 : 0) | (assisters ? 8 : 0)));
        for (const auto* model : {&dm.killerModel, &dm.victimModel}) {
            const auto valid = valid_dm_identity(*model, maxSkinIdentity, true);
            block.put(static_cast<std::uint8_t>(valid ? model->size() : 0));
            if (valid) block.data += *model;
        }
        if (assisters) {
            block.put(static_cast<std::uint8_t>(assisters));
            for (auto id : dm.assisters) if (id) block.put(id);
        }
        ++count;
    }
    if (!count) return;
    out += dmKillMarker;
    out.push_back(static_cast<char>(count));
    out += block.data;
}

static bool read_dm_kill_actors(Reader& body, bool dm,
    std::array<std::optional<DeathmatchKillActors>, maxEventsPerSnapshot>& entries)
{
    if (!body.rest.starts_with(dmKillMarker)) return true;
    if (!dm) return false;
    body.rest.remove_prefix(dmKillMarker.size());
    std::uint8_t count{};
    if (!body.get(count) || !count || count > entries.size()) return false;
    for (unsigned i = 0; i < count; ++i) {
        std::uint8_t index{}, flags{};
        DeathmatchKillActors row;
        if (!body.get(index) || index >= entries.size() || entries[index] ||
            !body.get(row.killer) || !row.killer || !body.get(row.victim) || !row.victim ||
            row.killer == row.victim || !body.get(flags) || flags > 15) return false;
        row.killerBot = (flags & 1) != 0;
        row.victimBot = (flags & 2) != 0;
        row.wallbang = (flags & 4) != 0;
        for (auto* model : {&row.killerModel, &row.victimModel}) {
            std::uint8_t length{};
            if (!body.get(length) || length > body.rest.size()) return false;
            const auto name = body.rest.substr(0, length);
            if (!valid_dm_identity(name, maxSkinIdentity, true)) return false;
            *model = name;
            body.rest.remove_prefix(length);
        }
        if (flags & 8) {
            std::uint8_t size{};
            if (!body.get(size) || !size || size > row.assisters.size()) return false;
            for (std::size_t j = 0; j < size; ++j) {
                const auto prior = std::span(row.assisters).first(j);
                auto& id = row.assisters[j];
                if (!body.get(id) || !id || id == row.killer || id == row.victim ||
                    std::ranges::find(prior, id) != prior.end()) return false;
            }
        }
        entries[index] = std::move(row);
    }
    return true;
}

static constexpr std::size_t maxBodyBytes = 768;
static constexpr float unitsPerTranslation = 8.f;
static constexpr float unitsPerGround = 1000.f; // ground offset is in metres, not cm
// The omitted quaternion component is the largest (and made positive).
static constexpr float unitsPerRotation = 511.f * std::numbers::sqrt2_v<float>;

static std::shared_ptr<const agents::BodyPoseKey> read_pose(std::string_view data)
{
    std::array<Bytef, 11 + 14 * agents::max_bones> plain;
    uLongf size = plain.size();
    uLong consumed = static_cast<uLong>(data.size());
    if (uncompress2(plain.data(), &size, reinterpret_cast<const Bytef*>(data.data()), &consumed) != Z_OK
        || consumed != data.size()) return {};
    Reader reader(std::string_view(reinterpret_cast<const char*>(plain.data()), size));
    auto key = std::make_shared<agents::BodyPoseKey>();
    std::int16_t ground{};
    if (!reader.get(key->rig) || !key->rig || !reader.get(key->bones) || !key->bones
        || key->bones > agents::max_bones || !reader.get(ground)) return {};
    key->pose.ground = ground / unitsPerGround;
    for (std::size_t i = 0; i < key->bones; ++i) {
        if (i % 8 == 0) {
            std::uint8_t mask = 0;
            if (!reader.get(mask)) return {};
            for (std::size_t bit = 0; bit < 8; ++bit) {
                if (!(mask & (1u << bit))) continue;
                if (i + bit >= key->bones) return {};
                key->changed.set(i + bit);
            }
        }
        if (!key->changed[i]) continue;
        auto& joint = key->pose.joints[i];
        for (int i = 0; i < 3; ++i) {
            std::int8_t small{};
            if (!reader.get(small)) return {};
            std::int16_t field = small;
            if (small == -128 && !reader.get(field)) return {};
            joint.translation[i] = field / unitsPerTranslation;
        }
        std::uint32_t packed{};
        if (!reader.get(packed)) return {};
        const auto largest = static_cast<int>(packed & 3u);
        auto values = packed >> 2;
        float squared = 0.f;
        for (int i = 0; i < 4; ++i) {
            if (i == largest) continue;
            const auto value = (static_cast<int>(values & 1023u) - 511) / unitsPerRotation;
            values >>= 10;
            joint.rotation[i] = value;
            squared += value * value;
        }
        if (squared > .76f) return {};
        joint.rotation[largest] = std::sqrt(1.f - squared);
    }
    return reader.rest.empty() ? std::move(key) : nullptr;
}

std::optional<SnapshotBody> snapshot_body(std::uint64_t id, const agents::Rig& rig, const agents::Pose& pose)
{
    const auto bones = rig.parents().size();
    if (!id || !rig.pose_key() || !bones || bones > agents::max_bones) return std::nullopt;
    Writer plain;
    const auto position = [](float value) -> std::optional<std::int16_t> {
        const auto scaled = value * unitsPerTranslation;
        if (!std::isfinite(scaled) || scaled < -32768.f || scaled > 32767.f) return std::nullopt;
        return static_cast<std::int16_t>(std::lround(scaled));
    };
    plain.put(rig.pose_key());
    plain.put(static_cast<std::uint8_t>(bones));
    const auto groundScaled = pose.ground * unitsPerGround;
    if (!std::isfinite(groundScaled) || groundScaled < -32768.f || groundScaled > 32767.f) return std::nullopt;
    plain.put(static_cast<std::int16_t>(std::lround(groundScaled)));
    const auto& bind = rig.bind_pose();
    std::uint8_t mask = 0;
    for (std::size_t jointIndex = 0; jointIndex < bones; ++jointIndex) {
        if (jointIndex % 8 == 0) {
            mask = 0;
            for (std::size_t bit = 0; bit < 8 && jointIndex + bit < bones; ++bit) {
                const auto& current = pose.joints[jointIndex + bit];
                const auto& rest = bind.joints[jointIndex + bit];
                if (current.translation != rest.translation || current.rotation != rest.rotation)
                    mask |= static_cast<std::uint8_t>(1u << bit);
            }
            plain.put(mask);
        }
        if (!(mask & (1u << (jointIndex % 8)))) continue;
        const auto& joint = pose.joints[jointIndex];
        for (int i = 0; i < 3; ++i) {
            const auto value = position(joint.translation[i]);
            if (!value) return std::nullopt;
            if (*value >= -127 && *value <= 127) {
                plain.put(static_cast<std::int8_t>(*value));
            } else {
                plain.put<std::int8_t>(-128);
                plain.put(*value);
            }
        }
        const float length = glm::length(joint.rotation);
        if (!std::isfinite(length) || length < .99f || length > 1.01f) return std::nullopt;
        const auto rotation = joint.rotation / length;
        int largest = 0;
        for (int i = 1; i < 4; ++i)
            if (std::abs(rotation[i]) > std::abs(rotation[largest])) largest = i;
        std::uint32_t packed = static_cast<std::uint32_t>(largest);
        unsigned shift = 2;
        const float sign = rotation[largest] < 0.f ? -1.f : 1.f;
        for (int i = 0; i < 4; ++i) {
            if (i == largest) continue;
            const auto field = std::clamp(std::lround(sign * rotation[i] * unitsPerRotation), -511L, 511L);
            packed |= static_cast<std::uint32_t>(field + 511) << shift;
            shift += 10;
        }
        plain.put(packed);
    }
    std::string packed(maxBodyBytes, '\0');
    uLongf size = packed.size();
    if (compress2(reinterpret_cast<Bytef*>(packed.data()), &size,
                  reinterpret_cast<const Bytef*>(plain.data.data()),
                  static_cast<uLong>(plain.data.size()), Z_BEST_SPEED) != Z_OK) return std::nullopt;
    packed.resize(size);
    auto quantized = read_pose(packed);
    if (!quantized) return std::nullopt;
    return SnapshotBody{id, std::move(packed), std::move(quantized)};
}

static std::uint64_t turn_actor(const Snapshot& snapshot, std::size_t index)
{
    if (snapshot.deathmatchActive)
        return index < snapshot.deathmatch.size() ? snapshot.deathmatch[index].player.id : 0;
    return index < snapshot.players.size() ? snapshot.players[index].id : 0;
}

static std::string turn_block(const Snapshot& snapshot)
{
    Writer out;
    out.data.append(turnMarker);
    out.put<std::uint8_t>(0);
    std::uint8_t count = 0;
    const auto size = snapshot.deathmatchActive ? snapshot.deathmatch.size() : roomCapacity;
    for (std::size_t index = 0; index < size; ++index) {
        const auto id = turn_actor(snapshot, index);
        if (const auto* turn = id ? snapshot.turn_for(id) : nullptr) {
            TurnCodec::put(out, static_cast<std::uint8_t>(index), *turn);
            ++count;
        }
    }
    out.data[turnMarker.size()] = static_cast<char>(count);
    return std::move(out.data);
}

namespace {

template<int Level>
bool compress_deathmatch(std::span<char> input, std::span<Bytef> output, std::size_t& size)
{
    struct Deflater {
        z_stream stream{};
        ~Deflater() { if (stream.state) deflateEnd(&stream); }
    };
    // Keep zlib's workspace on each room worker and reset the stream for every datagram.
    thread_local Deflater deflater;
    auto& stream = deflater.stream;
    if (!stream.state && deflateInit(&stream, Level) != Z_OK) return false;
    stream.next_in = reinterpret_cast<Bytef*>(input.data());
    stream.avail_in = static_cast<uInt>(input.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<uInt>(output.size());
    const auto result = deflate(&stream, Z_FINISH);
    size = stream.total_out;
    deflateReset(&stream);
    return result == Z_STREAM_END;
}

} // namespace

std::string encode_snapshot(const Snapshot& snapshot, std::uint64_t baseline,
                            const SnapshotHistory& history, std::uint64_t eventThrough,
                            std::span<const RoomEvent> events, std::size_t* eventsWritten,
                            GameProtocol protocol, bool eventWeapons, bool parityState, bool foleyMetadata, bool shotActors,
                            bool dmPresentation, bool dmNames)
{
    const AvSnapshot avSnap = to_av_snapshot(snapshot);
    std::vector<AvRoomEvent> avEvents;
    avEvents.reserve(events.size());
    for (const auto& e : events) {
        avEvents.push_back(to_av_event(e));
    }
    std::size_t written = 0;
    auto out = deathmatch_poses(snapshot);
    const bool hasBoundary = protocol == GameProtocol::current && snapshot.deathmatchBoundary.has_value();
    if (hasBoundary) {
        const auto& boundary = *snapshot.deathmatchBoundary;
        if (!snapshot.deathmatchActive || !snapshot.duel || !boundary.valid() ||
            boundary.mapGeneration != snapshot.duel->mapGeneration) return {};
        Writer block;
        block.data.append(dmLayoutMarker);
        block.put(dmLayoutBoundary);
        block.put(boundary.mapGeneration);
        block.put(boundary.centerXmm);
        block.put(boundary.centerZmm);
        block.put(boundary.radiusMm);
        out += block.data;
    }
    if (protocol == GameProtocol::current && snapshot.deathmatchWalls) {
        const auto& walls = *snapshot.deathmatchWalls;
        if (hasBoundary || !snapshot.deathmatchActive || !snapshot.duel || !walls.valid() ||
            walls.generation != snapshot.duel->mapGeneration) return {};
        Writer block;
        block.data.append(dmLayoutMarker);
        block.put(dmLayoutWalls);
        block.put(walls.generation);
        block.put(walls.count);
        block.put(walls.standing);
        out += block.data;
    }
    if (dmPresentation && protocol == GameProtocol::current) {
        out += dm_presentation_block(snapshot, baseline, history);
        if (dmNames) out += dm_names_block(snapshot);
    }
    if (protocol == GameProtocol::current && snapshot.deathmatchActive) out += dm_assist_scores(snapshot);
    if (protocol == GameProtocol::current && snapshot.turns) out += turn_block(snapshot);
    if (protocol == GameProtocol::current && snapshot.bodyPose && !snapshot.deathmatchActive) {
        const auto& pose = *snapshot.bodyPose;
        if (pose.packed.empty() || pose.packed.size() > maxBodyBytes) return {};
        Writer block;
        block.data.append(bodyMarker);
        block.put(pose.id);
        block.put(static_cast<std::uint16_t>(pose.packed.size()));
        block.data += pose.packed;
        out += block.data;
    }
    if (parityState && protocol == GameProtocol::current) {
        Writer phase;
        phase.data.append(cadenceMarker);
        std::uint8_t mask = 0;
        for (std::size_t seat = 0; seat < roomCapacity; ++seat)
            if (snapshot.players[seat].weapon.nominalPhase) mask |= 1u << seat;
        phase.put(mask);
        for (std::size_t seat = 0; seat < roomCapacity; ++seat)
            if (mask & (1u << seat)) phase.put(*snapshot.players[seat].weapon.nominalPhase);
        out += phase.data;
    }
    if (parityState && protocol == GameProtocol::current && snapshot.neonPrediction)
        out += neon_block(*snapshot.neonPrediction);
    if (protocol == GameProtocol::current && (snapshot.observedPose || snapshot.observedSkins)) {
        Writer observed;
        observed.data.append(observedMarker);
        const auto& pose = snapshot.observedPose;
        observed.put<std::uint8_t>((pose ? 1 : 0) | (snapshot.observedSkins ? 2 : 0) |
            (pose && pose->input ? 4 : 0));
        if (pose) {
            observed.put(pose->presentationTick);
            observed.put(pose->equipTicks);
            observed.put(std::bit_cast<std::uint64_t>(pose->cameraRecoil.yaw));
            observed.put(std::bit_cast<std::uint64_t>(pose->cameraRecoil.pitch));
            if (pose->input) write_observed_input(observed, *pose->input);
        }
        if (snapshot.observedSkins)
            for (const auto& skins : *snapshot.observedSkins) write_slot_skins(observed, skins);
        out += observed.data;
    }
    for (;;) {
        const AvBytes encoded = av_net_encode_snapshot(
            &avSnap, baseline, lookup_history_snapshot, &history, eventThrough,
            avEvents.empty() ? nullptr : avEvents.data(), avEvents.size(), &written);
        if (!encoded.data) return {};
        const auto prefix = out.size();
        if (eventWeapons && protocol == GameProtocol::current)
            append_event_weapons(out, events.first(written));
        const bool canCompress = hasBoundary || snapshot.deathmatch.size() > 11 ||
            (snapshot.deathmatchActive && snapshot.turns && protocol == GameProtocol::current);
        const auto anchorBegin = out.size();
        if (parityState && protocol == GameProtocol::current) {
            const auto base = out.size() + encoded.len;
            const auto budget = canCompress ? maxEventHitAnchorBytes
                : base < maxSealedBody ? maxSealedBody - base : 0;
            append_hit_anchors(out, events.first(written), budget);
        }
        const auto foleyBegin = out.size();
        if (foleyMetadata && protocol == GameProtocol::current) {
            const auto base = out.size() + encoded.len;
            const auto budget = canCompress ? maxEventFoleyMetaBytes
                : base < maxSealedBody ? maxSealedBody - base : 0;
            append_foley_metadata(out, events.first(written), budget);
        }
        const auto foleyBytes = out.size() - foleyBegin;
        const auto actorBegin = out.size();
        if (shotActors && protocol == GameProtocol::current)
            append_shot_actors(out, events.first(written));
        const auto actorBytes = out.size() - actorBegin;
        if (snapshot.deathmatchActive && protocol == GameProtocol::current)
            append_dm_kill_actors(out, events.first(written));
        if (protocol == GameProtocol::current) {
            const auto* prior = history.find(baseline);
            const bool hasPrior = prior && prior->generation == snapshot.generation;
            const bool changed = hasPrior
                ? snapshot.doorDamage != prior->doorDamage || snapshot.extraMapDoors != prior->extraMapDoors
                : !snapshot.doorDamage.empty() || !snapshot.extraMapDoors.empty();
            if (changed) {
                if (snapshot.doorDamage.size() > UINT8_MAX || snapshot.extraMapDoors.size() > UINT8_MAX) {
                    av_net_bytes_free(encoded);
                    return {};
                }
                Writer doors;
                doors.data.append(doorDamageMarker);
                doors.put(static_cast<std::uint8_t>(snapshot.doorDamage.size()));
                for (const auto stage : snapshot.doorDamage) doors.put(stage);
                doors.put(static_cast<std::uint8_t>(snapshot.extraMapDoors.size()));
                for (const auto state : snapshot.extraMapDoors) doors.put(state);
                out += doors.data;
            }
        }
        const auto anchorBytes = foleyBegin - anchorBegin;
        out.append(reinterpret_cast<const char*>(encoded.data), encoded.len);
        av_net_bytes_free(encoded);
        if (out.size() <= maxSealedBody) break;
        const auto try_compress = [&]() {
            if (!canCompress) return false;
            std::array<Bytef, maxSealedBody - compressedDM.size()> packed;
            std::size_t size = 0;
            if (compress_deathmatch<Z_BEST_SPEED>(out, packed, size) ||
                (protocol == GameProtocol::current && snapshot.turns &&
                 compress_deathmatch<Z_BEST_COMPRESSION>(out, packed, size))) {
                out.assign(compressedDM);
                out.append(reinterpret_cast<const char*>(packed.data()), size);
                return true;
            }
            return false;
        };
        if (try_compress()) break;
        if (actorBytes) {
            out.erase(actorBegin, actorBytes);
            if (out.size() <= maxSealedBody || try_compress()) break;
        }
        if (foleyBytes) {
            out.erase(foleyBegin, foleyBytes);
            if (out.size() <= maxSealedBody || try_compress()) break;
        }
        if (anchorBytes) {
            // Attachment metadata is visual-only; never reduce reliable
            // gameplay event count or fail a snapshot just to fit it.
            out.erase(anchorBegin, anchorBytes);
            if (out.size() <= maxSealedBody || try_compress()) break;
        }
        out.resize(prefix);
        if (!written) return {};
        avEvents.resize(written - 1);
    }
    if (eventsWritten) {
        *eventsWritten = written;
    }
    return out;
}

static std::optional<Snapshot> decode_body(Reader& body, const SnapshotHistory& history,
                                           EventBatch* events)
{
    const bool dm = body.rest.starts_with(dmMarker);
    std::vector<DeathmatchPlayer> roster;
    std::uint8_t count = 0;
    if (dm) {
        body.rest.remove_prefix(dmMarker.size());
        if (!body.get(count) || (count & 127) >= maxDeathmatchPlayers) return std::nullopt;
        roster.resize(count & 127);
        for (auto& entry : roster) {
            auto& m = entry.player.movement;
            if (!body.get(entry.player.id) || !entry.player.id || !body.get(entry.life)
                || !body.get(entry.kills) || !body.get(entry.deaths)
                || !body.get(entry.player.weapon.health)) return std::nullopt;
            for (auto* v : {&m.position.x, &m.position.y, &m.position.z, &m.velocity.x, &m.velocity.y, &m.velocity.z}) {
                std::int16_t cm;
                if (!body.get(cm)) return std::nullopt;
                *v = cm / 100.0;
            }
            std::uint16_t yaw;
            std::int16_t pitch;
            std::uint8_t crouch, flags;
            if (!body.get(yaw) || !body.get(pitch) || !body.get(crouch) || !body.get(flags)
                || std::abs(int(pitch)) > 16384 || flags > 7) return std::nullopt;
            m.view = {yaw * std::numbers::pi / 32768, pitch * std::numbers::pi / 32768};
            m.crouchAmount = crouch / 255.0;
            entry.bot = flags & 1;
            entry.protectedSpawn = flags & 2;
            m.grounded = flags & 4;
        }
    }
    std::optional<DeathmatchBoundary> boundary;
    std::optional<DeathmatchWallState> walls;
    if (body.rest.starts_with(dmLayoutMarker)) {
        if (!dm) return std::nullopt;
        body.rest.remove_prefix(dmLayoutMarker.size());
        std::uint8_t kind{};
        if (!body.get(kind)) return std::nullopt;
        if (kind == dmLayoutBoundary) {
            auto& value = boundary.emplace();
            if (!body.get(value.mapGeneration) || !body.get(value.centerXmm) || !body.get(value.centerZmm) ||
                !body.get(value.radiusMm) || !value.valid()) return std::nullopt;
        } else if (kind == dmLayoutWalls) {
            auto& value = walls.emplace();
            if (!body.get(value.generation) || !body.get(value.count) || !body.get(value.standing) ||
                !value.valid()) return std::nullopt;
        } else return std::nullopt;
    }
    const Snapshot* dmBaseline = nullptr;
    if (body.rest.starts_with(dmPresentationMarker)) {
        if (!dm || !read_dm_presentation(body, roster, history, dmBaseline)) return std::nullopt;
    }
    if (body.rest.starts_with(dmNamesMarker)) {
        if (!dm || !read_dm_names(body, roster)) return std::nullopt;
    }
    std::uint16_t deathmatchAssists{};
    if (!read_dm_assist_scores(body, dm, roster, deathmatchAssists)) return std::nullopt;
    std::optional<std::vector<std::pair<std::uint8_t, agents::PlantedTurn>>> turns;
    if (body.rest.starts_with(turnMarker)) {
        body.rest.remove_prefix(turnMarker.size());
        std::uint8_t entries;
        if (!body.get(entries) || entries > (dm ? roster.size() : roomCapacity)) return std::nullopt;
        turns.emplace(entries);
        std::uint32_t seen = 0;
        for (auto& [index, state] : *turns) {
            if (!TurnCodec::get(body, index, state) || (seen & (1u << index))) return std::nullopt;
            seen |= 1u << index;
        }
    }
    std::optional<SnapshotBody> sharedBody;
    if (!dm && body.rest.starts_with(bodyMarker)) {
        body.rest.remove_prefix(bodyMarker.size());
        std::uint64_t id{};
        std::uint16_t length{};
        if (!body.get(id) || !id || !body.get(length) || !length || length > maxBodyBytes
            || length > body.rest.size()) return std::nullopt;
        const auto packed = body.rest.substr(0, length);
        auto key = read_pose(packed);
        if (!key) return std::nullopt;
        sharedBody = SnapshotBody{id, std::string(packed), std::move(key)};
        body.rest.remove_prefix(length);
    }
    std::array<std::optional<std::uint32_t>, roomCapacity> nominalPhases;
    if (body.rest.starts_with(cadenceMarker)) {
        body.rest.remove_prefix(cadenceMarker.size());
        std::uint8_t mask = 0;
        if (!body.get(mask) || mask >= (1u << roomCapacity)) return std::nullopt;
        for (std::size_t seat = 0; seat < roomCapacity; ++seat) {
            if (!(mask & (1u << seat))) continue;
            std::uint32_t phase;
            if (!body.get(phase)) return std::nullopt;
            nominalPhases[seat] = phase;
        }
    }
    std::optional<sim::NeonPrediction> neonPrediction;
    if (!dm && body.rest.starts_with(neonMarker)) {
        body.rest.remove_prefix(neonMarker.size());
        neonPrediction = read_neon_block(body);
        if (!neonPrediction) return std::nullopt;
    }
    std::optional<ObservedWeaponPose> observedPose;
    std::optional<std::array<SlotSkins, roomCapacity>> observedSkins;
    if (!dm && body.rest.starts_with(observedMarker)) {
        body.rest.remove_prefix(observedMarker.size());
        std::uint8_t flags;
        if (!body.get(flags) || !(flags & 3) || flags > 7 || ((flags & 4) && !(flags & 1)))
            return std::nullopt;
        if (flags & 1) {
            auto& pose = observedPose.emplace();
            std::uint64_t yaw, pitch;
            if (!body.get(pose.presentationTick) || !body.get(pose.equipTicks) ||
                !body.get(yaw) || !body.get(pitch)) return std::nullopt;
            pose.cameraRecoil = {std::bit_cast<double>(yaw), std::bit_cast<double>(pitch)};
            if (!std::isfinite(pose.cameraRecoil.yaw) || !std::isfinite(pose.cameraRecoil.pitch) ||
                ((flags & 4) && !read_observed_input(body, pose.input.emplace()))) return std::nullopt;
        }
        if (flags & 2)
            for (auto& skins : observedSkins.emplace())
                if (!read_slot_skins(body, skins)) return std::nullopt;
    }
    std::optional<std::uint8_t> weaponCount;
    std::array<std::string_view, maxEventsPerSnapshot> eventWeapons;
    if (body.rest.starts_with(eventWeaponMarker)) {
        body.rest.remove_prefix(eventWeaponMarker.size());
        std::uint8_t count;
        if (!body.get(count) || count == 0 || count > eventWeapons.size()) return std::nullopt;
        weaponCount = count;
        for (auto& weapon : std::span(eventWeapons).first(count)) {
            std::uint8_t length;
            if (!body.get(length) || length > body.rest.size()) return std::nullopt;
            weapon = body.rest.substr(0, length);
            if (!valid_event_weapon(weapon)) return std::nullopt;
            body.rest.remove_prefix(length);
        }
    }
    std::array<std::optional<HitAnchorMetadata>, maxEventsPerSnapshot> hitAnchors{};
    if (!read_hit_anchors(body, hitAnchors)) return std::nullopt;
    std::array<std::optional<FoleyMetadata>, maxEventsPerSnapshot> foleyMeta{};
    if (!read_foley_metadata(body, foleyMeta)) return std::nullopt;
    std::array<ShotActor, maxEventsPerSnapshot> shotActors{};
    if (!read_shot_actors(body, shotActors)) return std::nullopt;
    std::array<std::optional<DeathmatchKillActors>, maxEventsPerSnapshot> dmKills{};
    if (!read_dm_kill_actors(body, dm, dmKills)) return std::nullopt;
    std::optional<std::vector<std::uint8_t>> doorDamage;
    std::vector<std::uint16_t> extraMapDoors;
    if (body.rest.starts_with(doorDamageMarker)) {
        body.rest.remove_prefix(doorDamageMarker.size());
        std::uint8_t count;
        if (!body.get(count) || count > body.rest.size()) return std::nullopt;
        const auto stages = body.rest.substr(0, count);
        doorDamage.emplace(stages.begin(), stages.end());
        body.rest.remove_prefix(count);
        if (!body.get(count) || count > body.rest.size() / sizeof(std::uint16_t)) return std::nullopt;
        extraMapDoors.resize(count);
        for (auto& state : extraMapDoors) if (!body.get(state)) return std::nullopt;
    }
    AvSnapshot avSnap{};
    AvEventBatch avBatch{};
    std::size_t consumed = 0;
    const AvSlice slice{reinterpret_cast<const std::uint8_t*>(body.rest.data()), body.rest.size()};
    struct DecodeBaseline {
        const SnapshotHistory& history;
        mutable const Snapshot* snapshot = nullptr;
    } lookup{history};
    const auto lookupBaseline = [](const void* data, std::uint64_t sequence, AvSnapshot* out) {
        const auto& context = *static_cast<const DecodeBaseline*>(data);
        context.snapshot = context.history.find(sequence);
        if (!context.snapshot) return false;
        *out = to_av_snapshot(*context.snapshot);
        return true;
    };
    if (!av_net_decode_snapshot(slice, lookupBaseline, &lookup, &avSnap, &avBatch, &consumed)) {
        return std::nullopt;
    }
    body.rest.remove_prefix(consumed);
    if (weaponCount && *weaponCount != avBatch.count) return std::nullopt;
    for (std::size_t i = avBatch.count; i < hitAnchors.size(); ++i)
        if (hitAnchors[i] || foleyMeta[i] || shotActors[i].id || dmKills[i]) return std::nullopt;
    auto result = from_av_snapshot(avSnap);
    if (doorDamage) {
        result.doorDamage = std::move(*doorDamage);
        result.extraMapDoors = std::move(extraMapDoors);
    } else if (lookup.snapshot) {
        result.doorDamage = lookup.snapshot->doorDamage;
        result.extraMapDoors = lookup.snapshot->extraMapDoors;
    }
    if (dmBaseline && dmBaseline->generation != result.generation) return std::nullopt;
    if (observedPose && observedPose->presentationTick > result.tick) return std::nullopt;
    result.observedPose = std::move(observedPose);
    result.observedSkins = std::move(observedSkins);
    if (sharedBody && std::ranges::find(result.players, sharedBody->id, &PlayerState::id)
                      == result.players.end()) return std::nullopt;
    result.bodyPose = std::move(sharedBody);
    if (neonPrediction && !valid_neon_at(*neonPrediction, result)) return std::nullopt;
    result.neonPrediction = std::move(neonPrediction);
    if (dm) {
        if (!result.duel || result.duel->slot != 0) return std::nullopt;
        if (boundary && boundary->mapGeneration != result.duel->mapGeneration) return std::nullopt;
        if (walls && walls->generation != result.duel->mapGeneration) return std::nullopt;
        result.deathmatchBoundary = boundary;
        result.deathmatchWalls = walls;
        result.deathmatchActive = true;
        result.deathmatchAssists = deathmatchAssists;
        result.protectedSpawn = count & 128;
        result.deathmatch = std::move(roster);
        if (!result.deathmatch.empty()) {
            result.players[1] = result.deathmatch.front().player;
            // The nearest row is legacy positional context, not a Duel seat.
            const auto health = result.players[1].weapon.health;
            result.players[1].weapon = {};
            result.players[1].weapon.health = health;
        }
    }
    for (std::size_t seat = 0; seat < roomCapacity; ++seat) {
        if (nominalPhases[seat] && !result.players[seat].id) return std::nullopt;
        result.players[seat].weapon.nominalPhase = nominalPhases[seat];
    }
    if (turns) {
        auto& decoded = result.turns.emplace();
        for (const auto& [index, state] : *turns) {
            const auto id = turn_actor(result, index);
            if (!id || result.turn_for(id)) return std::nullopt;
            decoded.push_back({id, state});
        }
    }
    EventBatch batch{avBatch.through, {}};
    if (events) batch.events.reserve(avBatch.count);
    for (std::uint8_t i = 0; i < avBatch.count; ++i) {
        if (!events && (!weaponCount || eventWeapons[i].empty()) && !hitAnchors[i] && !foleyMeta[i] &&
            !shotActors[i].id && !dmKills[i]) continue;
        auto event = from_av_event(avBatch.events[i]);
        if (weaponCount && !eventWeapons[i].empty()) {
            auto* weapon = event_weapon(event.payload);
            if (!weapon) return std::nullopt;
            *weapon = eventWeapons[i];
        }
        if (hitAnchors[i]) {
            auto* hit = std::get_if<HitEvent>(&event.payload);
            if (!hit) return std::nullopt;
            hit->anchor = hitAnchors[i];
        }
        if (foleyMeta[i]) {
            auto* foley = std::get_if<FoleyEvent>(&event.payload);
            if (!foley) return std::nullopt;
            foley->meta = std::move(*foleyMeta[i]);
        }
        if (shotActors[i].id) {
            auto* shot = std::get_if<ShotEvent>(&event.payload);
            if (!shot) return std::nullopt;
            shot->actorId = shotActors[i].id;
            shot->actorLife = shotActors[i].life;
        }
        if (dmKills[i]) {
            auto* kill = std::get_if<KillEvent>(&event.payload);
            if (!kill) return std::nullopt;
            kill->deathmatch = std::move(dmKills[i]);
        }
        if (events) batch.events.push_back(std::move(event));
    }
    if (events) *events = std::move(batch);
    return result;
}

std::optional<Snapshot> decode_snapshot(Reader& body, const SnapshotHistory& history,
                                        EventBatch* events)
{
    if (body.rest.size() > maxSealedBody) return std::nullopt;
    if (!body.rest.starts_with(compressedDM)) return decode_body(body, history, events);
    const auto packed = body.rest.substr(compressedDM.size());
    // One ordinary snapshot, one datagram of roster poses, and one turn block.
    std::array<Bytef, 2 * maxSealedBody + turnMarker.size() + 1 +
        (maxDeathmatchPlayers - 1) * TurnCodec::maxRowBytes + maxEventWeaponBytes +
        maxCadenceBytes + maxEventHitAnchorBytes + maxEventFoleyMetaBytes +
        maxEventShotActorBytes + maxDmPresentationBytes + dmBoundaryBytes + maxDmKillBytes + maxDmNamesBytes + maxDmAssistBytes +
        doorDamageMarker.size() + 1 + 3 * UINT8_MAX + 1 + 128> plain; // Includes bounded Neon prediction prefix.
    uLongf size = plain.size();
    uLong consumed = static_cast<uLong>(packed.size());
    if (uncompress2(plain.data(), &size, reinterpret_cast<const Bytef*>(packed.data()), &consumed) != Z_OK
        || consumed != packed.size()) return std::nullopt;
    Reader reader(std::string_view(reinterpret_cast<const char*>(plain.data()), size));
    if (!reader.rest.starts_with(dmMarker)) return std::nullopt;
    auto result = decode_body(reader, history, events);
    if (!reader.rest.empty()) return std::nullopt;
    body.rest = {};
    return result;
}

} // namespace av::net
