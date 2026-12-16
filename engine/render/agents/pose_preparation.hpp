#pragma once
#include "agent_data.hpp"
#include "pose_batch.hpp"
#include <stdexcept>

namespace av::agents {

// This is exactly the render-only math formerly inline in prepare_actor.
// Rig::matrices/apply_pitch/align_head read finalized rig arrays only.
// The owner pins the rig for the whole synchronous group; no add_clips,
// destruction, lazy resource loads or animation state mutation during work.
// Preserve the caller's inactive palette tail on the serial path.
inline void prepare_pose_matrices(const Rig& rig, const Pose& pose,
                                  glm::vec3 position, float yaw, float scale,
                                  float roll, bool aim_pitch_enabled, float pitch,
                                  std::span<const HeadCapsule> head,
                                  std::span<const glm::mat4> inverse_bind,
                                  glm::mat4& model,
                                  std::array<glm::mat4, max_bones>& joints,
                                  std::span<glm::mat4> palette)
{
    if (inverse_bind.size() > max_bones || inverse_bind.size() > palette.size())
        throw std::length_error("agent inverse bind palette");
    model = stage(position, yaw, scale, pose.ground, roll);
    joints = {};
    rig.matrices(pose, joints);
    if (aim_pitch_enabled) rig.apply_pitch(joints, pitch);
    rig.align_head(model, joints, head);
    for (std::size_t i = 0; i < inverse_bind.size(); ++i)
        palette[i] = joints[i] * inverse_bind[i];
}

[[nodiscard]] inline glm::vec3 pose_world_socket(
    const glm::mat4& model, const glm::mat4& joint, glm::vec3 local)
{
    return glm::vec3(model * joint * glm::vec4(local, 1));
}

// Owner resolves gait, reload/equip/ADS/death, clip transitions and pose
// interpolation first using existing animate(). Copy the final pose rather
// than borrowing Instance string_views, Animation, model cache or GPU data.
struct ActorPoseRequest {
    unsigned id{};
    std::uint64_t born{};
    Pose pose{};
    glm::vec3 position{};
    float yaw{}, scale{1}, roll{}, pitch{};
    bool aim_pitch_enabled{};
    bool available{};
    std::array<HeadCapsule, 3> head{};
    std::array<glm::mat4, max_bones> inverse_bind{};
    std::size_t bone_count{};
};

struct ActorPoseOutput {
    glm::mat4 model{};
    std::array<glm::mat4, max_bones> joints{}, palette{};
    std::size_t bone_count{};
};

// No GPU access. Caller uses only bone_count active palette entries, and
// reads joints for muzzle and face sockets using the original draw ordering.
inline bool compute_actor_pose(const Rig* rig, const ActorPoseRequest& input,
                               ActorPoseOutput& output)
{
    if (!rig || !input.available) return false;
    if (input.bone_count > max_bones) throw std::length_error("agent bone count");
    output.bone_count = input.bone_count;
    prepare_pose_matrices(*rig, input.pose, input.position, input.yaw, input.scale,
        input.roll, input.aim_pitch_enabled, input.pitch, input.head,
        std::span<const glm::mat4>(input.inverse_bind).first(input.bone_count),
        output.model, output.joints, output.palette);
    return true;
}

template<class FrameKey>
using ActorPoseBatch = PoseBatch<FrameKey, ActorPoseRequest, ActorPoseOutput>;

} // namespace av::agents
