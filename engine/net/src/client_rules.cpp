#include "av/net/client_types.hpp"
#include "av/net/deathmatch_report.hpp"
#include "engine/render/agents/agent_data.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace av::net {

void write_token(Writer& writer, const RoomToken& token)
{
    writer.put(token.room);
    writer.put(token.nonce);
    writer.put(token.expires);
    writer.put(token.signature);
}

std::optional<RoomToken> read_token(Reader& reader)
{
    RoomToken token;
    if (reader.get(token.room) && reader.get(token.nonce) && reader.get(token.expires)
        && reader.get(token.signature)) {
        return token;
    }
    return std::nullopt;
}

Tag session_key(const Challenge& proof, const RoomToken& token)
{
    Writer material{"AimVal session v1"};
    material.put(proof.nonce);
    material.put(token.signature);
    return mac(bytes(proof.cookie), material.data);
}

PlayerState predict_movement(PlayerState state, const sim::PlayerInput& input,
                             const sim::MovementRules& rules, const sim::CollisionWorld& world,
                             std::string_view weapon, double zoomMoveRatio,
                             std::span<const sim::MovementBlocker> blockers)
{
    sim::MovementModifiers modifiers{rules.weapon_run_speed(weapon), zoomMoveRatio};
    modifiers.blockers = blockers;
    rules.step(state.movement, input, world, modifiers);
    return state;
}

sim::MovementBlocker player_blocker(const sim::MovementRules& rules, const PlayerState& other)
{
    const auto& capsule = rules.capsule();
    return {other.movement.position, 1, capsule.radius,
            2.0 * capsule.half_height(other.movement.crouchAmount)};
}

std::vector<SmokeInstance> smoke_instances(std::span<const DuelSmokeState> wire)
{
    std::vector<SmokeInstance> result;
    for (const auto& smoke : wire) {
        result.push_back({smoke.agent,
            {smoke.position[0] / 1000.0, smoke.position[1] / 1000.0, smoke.position[2] / 1000.0},
            smoke.form});
    }
    return result;
}

std::vector<SmokeSphere> snapshot_smokes(const std::optional<DuelState>& duel,
                                         const SmokeTable& table, Tick now)
{
    if (!duel || duel->smokes.empty()) return {};
    return active_smokes(smoke_instances(duel->smokes), table, now);
}

bool duel_visible(const sim::ProjectileWorld& world, sim::Vec3 a, sim::Vec3 b, std::uint32_t* blocker)
{
    const auto delta = b - a;
    const auto distance = glm::length(delta);
    return distance == 0 || !world.opaque_crossing(a, delta / distance, distance, blocker);
}

bool duel_can_see(const sim::ProjectileWorld* world,
                  const sim::MovementRules& rules,
                  const sim::PlayerState& viewer,
                  const sim::PlayerState& target,
                  const SightConfig& config,
                  std::span<const SmokeSphere> smokes,
                  SightBlockers* blockers)
{
    const auto viewerEye = rules.interpolate(viewer, viewer, 1).eye;
    const auto targetHead = rules.interpolate(target, target, 1).eye;
    const auto targetFeet = target.position + sim::Vec3(0.0, 0.1, 0.0);
    const auto targetChest = (targetFeet + targetHead) * 0.5;
    const double cosPitch = std::cos(viewer.view.pitch);
    const sim::Vec3 forward{
        -std::sin(viewer.view.yaw) * cosPitch,
        std::sin(viewer.view.pitch),
        -std::cos(viewer.view.yaw) * cosPitch};
    const double cosHalfAngle = std::cos(config.coneHalfAngleRadians);
    const std::array points{targetHead, targetChest, targetFeet};
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto& point = points[i];
        const auto delta = point - viewerEye;
        const double distance = glm::length(delta);
        if (distance == 0) return true;
        if (distance > config.maxRangeMeters) continue;
        const auto direction = delta / distance;
        if (glm::dot(direction, forward) < cosHalfAngle) continue;
        if (!smokes.empty() && smoke_occludes(smokes, viewerEye, point)) continue;
        if (!world) return true;
        if (!blockers) {
            // The ray tests the cached triangle again, so a collision or map change is safe.
            struct Hint { SightBlockers triangles{UINT32_MAX, UINT32_MAX, UINT32_MAX}; };
            static thread_local std::array<Hint, 1024> recent{};
            const auto from = reinterpret_cast<std::uintptr_t>(&viewer) / alignof(sim::PlayerState);
            const auto to = reinterpret_cast<std::uintptr_t>(&target) / alignof(sim::PlayerState);
            blockers = &recent[(from * 31 + to) % recent.size()].triangles;
        }
        if (!world->opaque_crossing(viewerEye, direction, distance, &(*blockers)[i])) return true;
    }
    return false;
}

std::optional<TurnTuning> TurnTuning::from(const agents::Locomotion* locomotion)
{
    if (!locomotion || !locomotion->turn_settings()) return std::nullopt;
    return TurnTuning{*locomotion->turn_settings(), locomotion->turn_seconds(),
                      std::max(locomotion->blend().exit, 1e-3f)};
}

void TurnTuning::advance(agents::PlantedTurn& turn, const sim::PlayerState& m) const
{
    turn.update(static_cast<float>(m.view.yaw + std::numbers::pi), sim::tick_seconds,
                agents::plant_feet(m.grounded, {float(m.velocity.x), float(m.velocity.z)}),
                m.crouchAmount >= .5, settings, seconds, exitSeconds);
}

sim::PlayerState interpolate_movement(const sim::PlayerState& a, const sim::PlayerState& b, double fraction)
{
    auto pose = fraction < .5 ? a : b;
    for (int axis = 0; axis < 3; ++axis) {
        pose.position[axis] = std::lerp(a.position[axis], b.position[axis], fraction);
        pose.velocity[axis] = std::lerp(a.velocity[axis], b.velocity[axis], fraction);
    }
    pose.crouchAmount = std::lerp(a.crouchAmount, b.crouchAmount, fraction);
    pose.view.yaw = a.view.yaw + std::remainder(b.view.yaw - a.view.yaw, 2 * std::numbers::pi) * fraction;
    pose.view.pitch = std::lerp(a.view.pitch, b.view.pitch, fraction);
    return pose;
}

SnapshotPose sample_snapshot_pose(const agents::PlantedTurn& a, const agents::PlantedTurn& b,
    const sim::PlayerState& older, const sim::PlayerState& newer, Tick gap, double offset)
{
    if (offset <= 0 && gap) return {older, a};
    if (offset >= double(gap)) return {newer, b};
    const auto fraction = offset / double(gap);
    return {interpolate_movement(older, newer, fraction),
            agents::PlantedTurn::sample(a, b, static_cast<float>(fraction))};
}

SnapshotBodyView sample_snapshot_body(std::uint64_t id, const Snapshot* older,
                                     const Snapshot* newer, double fraction)
{
    const auto find = [&](const Snapshot* snapshot) -> std::shared_ptr<const agents::BodyPoseKey> {
        return snapshot && snapshot->bodyPose && snapshot->bodyPose->id == id
            ? snapshot->bodyPose->key : nullptr;
    };
    if (fraction <= 0.) return {nullptr, find(older)};
    if (fraction >= 1.) return {nullptr, find(newer)};
    auto a = find(older);
    auto b = find(newer);
    if (!a || !b || a->rig != b->rig || a->bones != b->bones) return {};
    return {std::move(a), std::move(b), static_cast<float>(fraction)};
}

void TurnTuning::advance_gap(agents::PlantedTurn& turn, const sim::PlayerState& older,
                            const sim::PlayerState& newer, Tick ticks) const
{
    for (Tick i = 1; i < ticks; ++i)
        advance(turn, interpolate_movement(older, newer, double(i) / double(ticks)));
    if (ticks) advance(turn, newer);
}

bool decode_deathmatch_report(Reader& reader, DeathmatchReport& report, std::uint32_t& generation, Tick& death)
{
    std::uint8_t length{}, count{};
    if (!reader.get(generation) || !reader.get(death) || !death || !reader.get(report.killer) ||
        !reader.get(report.killerHealth) || !reader.get(report.killerArmor) ||
        !reader.get(length) || length > maxEventIdentity || length > reader.rest.size()) return false;
    report.killerWeapon = reader.rest.substr(0, length);
    reader.rest.remove_prefix(length);
    if (!valid_dm_identity(report.killerWeapon, maxEventIdentity) ||
        !reader.get(count) || count > DeathmatchReport::maxCombatants) return false;
    report.opponents.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        DeathmatchCombatant row;
        std::uint8_t flags{};
        if (!reader.get(row.id) || !row.id || !reader.get(flags) || flags > 3 ||
            std::ranges::find(report.opponents, row.id, &DeathmatchCombatant::id) != report.opponents.end())
            return false;
        row.bot = (flags & 1) != 0;
        row.eliminated = (flags & 2) != 0;
        for (auto* totals : {&row.dealt, &row.taken}) {
            if (!reader.get(totals->damage)) return false;
            for (auto& hits : totals->hits) if (!reader.get(hits)) return false;
        }
        report.opponents.push_back(row);
    }
    return reader.rest.empty() && (!report.killer ||
        std::ranges::find(report.opponents, report.killer, &DeathmatchCombatant::id) != report.opponents.end());
}

} // namespace av::net
