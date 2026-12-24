#include "av/net/client_types.hpp"

#include <glm/geometric.hpp>

#include <cmath>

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
    return {other.movement.position, 1, capsule.radius, 1.96 - .6 * other.movement.crouchAmount};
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
        if (glm::dot(delta / distance, forward) < cosHalfAngle) continue;
        if (!smokes.empty() && smoke_occludes(smokes, viewerEye, point)) continue;
        if (!world || duel_visible(*world, viewerEye, point, blockers ? &(*blockers)[i] : nullptr))
            return true;
    }
    return false;
}

} // namespace av::net
