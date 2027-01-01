#pragma once

#include "av/sim/hitscan.hpp"
#include "av/sim/scene_doc.hpp"

#include <glm/mat4x4.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace av::sim {

inline constexpr double drillAirJumpLeadSeconds = .05;
[[nodiscard]] inline bool drill_native_motion(std::string_view motion)
{
    for (std::string_view prefix : {"stand", "crouch", "walk", "run", "jump", "fall", "land"})
        if (motion.starts_with(prefix)) return true;
    return false;
}

class DrillBodies {
public:
    [[nodiscard]] static DrillBodies load(const std::filesystem::path& file);
    [[nodiscard]] static nlohmann::json load_round_rules(const std::filesystem::path& file);

    // Position is the centre of a sphere or the feet of a humanoid.
    struct Pose {
        Vec3 position{};
        double yaw = 0;
        double scale = 1;
        double crouch = 0;
        double pitch = 0;
        double walkTime = 0;
        bool moving = false;
        bool running = false;
        Vec3 velocity{};
        bool hasVelocity = false;
        std::string_view moveDir = "forward";
        int airPhase = 0;
        double airTime = 0;
    };

    // Movement state the server and a client snapshot both carry, in metres and metres per second.
    // seconds is the animation clock, the server tick in seconds on both sides, so hits stay server
    // authoritative.
    struct PlayerMotion {
        Vec3 feet{};
        Vec3 velocity{};
        double viewYaw = 0;
        double crouch = 0;
        bool grounded = true;
        double seconds = 0;
        double pitch = 0;
    };

    // Pose of a player body. The rig faces (sin yaw, cos yaw), while a player's view yaw looks
    // along (-sin yaw, -cos yaw), so the rig turns half a circle from the view yaw. Drill bots
    // already carry a rig yaw and use Pose directly.
    [[nodiscard]] static Pose player_pose(const PlayerMotion& motion);

    // Static pose at the feet, for callers without movement state (dev tool overlays).
    [[nodiscard]] static Pose player_pose(const Vec3& feet, double viewYaw, double crouch)
    {
        return player_pose(PlayerMotion{feet, {}, viewYaw, crouch, true, 0.0});
    }

    static constexpr std::size_t shapeCount = 22;
    // The skull shapes sit on the Head bone. The Neck shape is also a head zone but is not part
    // of the skull, so the rendered head aligns to the skull only.
    [[nodiscard]] bool is_skull(std::size_t shape) const { return skull_[shape]; }
    using Shapes = std::array<HitShape, shapeCount>;

    struct Scratch;

    [[nodiscard]] std::span<const HitShape> place(const ActorBody& body, const Pose& pose,
                                                  Shapes& output) const;
    [[nodiscard]] std::span<const HitShape> place(const ActorBody& body, const Pose& pose,
                                                  Shapes& output, Scratch& scratch) const;

    // Compact subset in original attachment order: Head-bone head-zone shapes
    // only. Exact same pose, attachment and scale calculation as place().
    // For visual rig alignment only; never substitute for a collision body.
    [[nodiscard]] std::span<const HitShape> place_skulls(const ActorBody& body, const Pose& pose,
                                                        Shapes& output) const;

    // Places the humanoid shapes from precomputed posed rig joints (matching Rig bone order or
    // mapped via boneNames) so client overlays track the exact rendered third-person pose through
    // weapon holds, equip/reload overlays, pitch, and blend transitions.
    [[nodiscard]] std::span<const HitShape> place_from_bones(
        std::span<const glm::mat4> joints, const glm::mat4& model, double scale,
        Shapes& output, std::span<const std::string> boneNames = {}) const;

    // World centre of a named rig bone for a pose, in metres above the pose feet. Tests and dev
    // overlays use it to check that a shape stays attached to its bone through a clip.
    [[nodiscard]] std::optional<Vec3> bone_center(const ActorBody& body, const Pose& pose,
                                                  std::string_view bone) const;
    // The rig bone a shape rides on, for tests and dev overlays.
    [[nodiscard]] std::string_view shape_bone(std::size_t shape) const
    {
        return names_[attachments_[shape].bone];
    }

private:
    struct Joint {
        Vec3 translation{};
        glm::dquat orientation{1, 0, 0, 0};
    };

public:
    // Reusable CPU working buffers for skeleton evaluation so repeated place calls avoid
    // per-frame heap allocations.
    struct Scratch {
        std::string baseBuf;
        std::string keyBuf;
        std::vector<Joint> anim;
        std::vector<Joint> mix;
        std::vector<Joint> local;
        std::vector<glm::dmat4> bones;
    };

private:
    struct SkeletonPose {
        double scale = 1;
        glm::dquat yaw{1, 0, 0, 0};
    };
    struct Track {
        bool loopSeam = false;
        std::vector<std::uint16_t> moving;
        std::vector<Joint> frames;
    };
    struct Clip {
        unsigned frames = 1;
        double duration = 0;
        double ground = 0;
        const std::vector<Joint>* base = nullptr;
        const Track* track = nullptr;
    };
    struct Attachment {
        std::uint16_t bone = 0;
        glm::dmat4 frame{1.0};
    };
    struct PitchBone {
        std::uint16_t bone = 0;
        double weight = 0;
    };

    enum class Bones { Hitboxes, Skulls, All };
    [[nodiscard]] SkeletonPose skeleton(const ActorBody& body, const Pose& pose,
                                        Scratch& scratch, Bones bones) const;

    Shapes shapes_{};
    std::array<Attachment, shapeCount> attachments_{};
    std::array<bool, shapeCount> skull_{};
    std::uint32_t skullMask_{};
    std::vector<std::string> names_;
    std::vector<int> parents_;
    std::vector<std::uint16_t> animated_;
    std::array<std::size_t, 2> shoulders_{}; // L_Shoulder, R_Shoulder
    std::vector<Joint> bind_;
    // Clips point into these two maps, so copies must keep all three alive together.
    struct Motion {
        std::map<std::string, std::vector<Joint>, std::less<>> bases;
        std::map<std::string, Track, std::less<>> tracks;
        std::map<std::string, Clip, std::less<>> clips;
        std::vector<std::size_t> hitboxBones;
        std::vector<std::size_t> skullBones;
    };
    std::shared_ptr<const Motion> motion_;
    std::vector<PitchBone> pitchBones_;
    double sphereRadius_ = 0;
};

}
