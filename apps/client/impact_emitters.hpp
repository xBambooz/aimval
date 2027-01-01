// Upstream app/site/next/js/OkAdunfX.js valHeadshotRenderer, openVaim 1.5.1.
#pragma once

#include "av/render/static_map.hpp"
#include "confirmed_hit_attachment.hpp"
#include "av/net/hit_attachment.hpp"
#include "av/sim/collision.hpp"
#include "av/sim/hitscan.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aimval {

using Vec3 = av::sim::Vec3;

inline constexpr double impact_tick_rate = 128.0;

[[nodiscard]] inline constexpr double seconds_to_impact_tick(double seconds) noexcept
{
    return seconds * impact_tick_rate;
}

// The hit shapes of one actor life as drawn this frame.
struct ActorHitPose {
    ConfirmedHitAttachment identity; // Drill bots: actor and born tick in generation.
    av::sim::DrillBodies::Shapes shapes{};
    std::size_t count{};
    [[nodiscard]] std::span<const av::sim::HitShape> hit_shapes() const noexcept
    { return count <= shapes.size() ? std::span<const av::sim::HitShape>(shapes.data(), count)
                                     : std::span<const av::sim::HitShape>{}; }
};

[[nodiscard]] ActorHitPose actor_hit_pose(ConfirmedHitAttachment identity,
                                          std::span<const av::sim::HitShape> shapes);

// A drill bot: only the actor is named here, DrillDraw adds the life from the drawn agent.
[[nodiscard]] inline ActorHitPose blood_anchor_pose(std::uint32_t actor, double /*yaw*/,
                                                    std::span<const av::sim::HitShape> shapes)
{
    return actor_hit_pose({actor}, shapes);
}

// Zero means the effect is not attached to anything.
[[nodiscard]] inline std::uint64_t hit_anchor_key(std::uint32_t actor, std::uint8_t shape) noexcept
{
    return actor ? (std::uint64_t(actor) << 8) | (std::uint64_t(shape) + 1) : 0;
}

struct EmitterCurve {
    bool present = false;
    bool has_c = false;
    bool has_r = false;
    bool has_k = false;
    bool has_k_hi = false;
    std::vector<float> c;
    std::vector<float> r_lo;
    std::vector<float> r_hi;
    std::vector<std::vector<float>> k;
    std::vector<std::vector<float>> k_hi;
};

[[nodiscard]] EmitterCurve parse_emitter_curve(const nlohmann::json& j);
[[nodiscard]] std::optional<std::vector<float>> pick(const EmitterCurve& v, double r);
[[nodiscard]] const std::vector<float>* curve(
    const EmitterCurve& v, double t, double r, std::vector<float>& out);

struct EmitterVertex {
    float c[3];
    float ax[3];
    float ay[3];
    float p[4];
    float g[4];
    float k[4];
    float t[4];
    float x[2];
};

struct WallImpactProfile {
    std::array<float, 3> dust, chips;
    float opacity, dust_scale, width, length;
    double speed, spread;
    float decal_tint = 1;
};

[[nodiscard]] WallImpactProfile wall_impact_profile(const av::sim::WallImpact& impact);

class ImpactEmitters {
public:
    static constexpr std::size_t MAXP = 160;
    static constexpr int NT = 8;

    explicit ImpactEmitters(const nlohmann::json& data, unsigned seed = 0,
                            std::string_view directory = {});

    bool spawn(Vec3 point, double tick, std::optional<Vec3> dir, Vec3 camera,
               std::uint64_t anchor = 0, const WallImpactProfile* wall = nullptr);
    // Moves an anchor's local-space particles, and its particles not yet emitted, with a hit shape.
    // Freeze local-space particles in their last world pose when their life ends.
    void detach(std::uint64_t anchor);
    void follow_pose(std::uint64_t anchor, Vec3 from, Vec3 to,
                     glm::dquat from_orientation, glm::dquat to_orientation);
    void update(double tick, const av::MapCamera& camera);

    [[nodiscard]] const std::vector<EmitterVertex>& vertices() const;
    [[nodiscard]] const std::vector<std::string>& textures() const;
    [[nodiscard]] std::size_t live() const;
    void clear();

private:
    enum class FlipMode {
        none,
        random_u,
        random_uv_independent,
    };

    enum class AlignMode {
        rectangle,
        square,
        velocity,
    };

    enum class SubInterp {
        linear,
        random,
        linear_blend,
    };

    struct EmitterSphere {
        bool surface = false;
        double r = 0.0;
        bool vel = false;
        double vel_scale = 0.0;
    };

    struct EmitterDef {
        int tex = 0;
        int count = 1;
        bool local = false;
        EmitterCurve life;
        EmitterCurve loc;
        EmitterCurve vel;
        EmitterCurve accel;
        EmitterCurve size;
        EmitterCurve rot;
        EmitterCurve size_life;
        EmitterCurve color;
        EmitterCurve alpha;
        EmitterCurve sub_index;
        std::array<float, 2> sub{1.0f, 1.0f};
        std::array<float, 2> pivot{0.0f, 0.0f};
        std::array<float, 3> tint{1.0f, 1.0f, 1.0f};
        FlipMode flip = FlipMode::none;
        AlignMode align = AlignMode::rectangle;
        SubInterp sub_interp = SubInterp::linear;
        float mode = 0.0f;
        double drag = 0.0;
        double drag_max = 0.0;
        bool world_accel = false;
        bool sphere_y_only = false;
        double cam_off = 0.0;
        double delay = 0.0;
        std::optional<EmitterSphere> sphere;
    };

    struct Particle {
        std::size_t emitter = 0;
        double t0 = 0.0;
        double life = 0.3;
        double drag = 0.0;
        std::vector<float> size;
        double r_col = 0.0;
        double r_size = 0.0;
        double rot = 0.0;
        int frame0 = 0;
        double scale = 1.0;
        float fx = 1.0f;
        float fy = 1.0f;
        Vec3 pos{0.0, 0.0, 0.0};
        Vec3 vel{0.0, 0.0, 0.0};
        Vec3 acc{0.0, 0.0, 0.0};
        float mode = 0.0f;
        std::array<float, 3> tint{1.0f, 1.0f, 1.0f};
        std::uint64_t anchor = 0;
        std::uint64_t source = 0; // Where a not yet born particle is emitted from.
        std::optional<std::array<float, 3>> color;
        float opacity = 1;
    };

    double rnd();

    std::mt19937 rng_;
    std::uniform_real_distribution<double> dist_{0.0, 1.0};

    std::array<std::array<double, 2>, 2> scale_dist_{{{0.0, 1.0}, {10000.0, 1.0}}};
    double size_scale_ = 1.0;
    double speed_ = 1.0;
    std::vector<std::string> textures_;
    std::vector<EmitterDef> emitters_;

    std::vector<Particle> live_;
    std::vector<Particle> spare_;
    std::vector<EmitterVertex> vertices_;
    std::optional<double> last_tick_;

    // Scratch vectors matching upstream F, R, U, tmp, D and curve outputs.
    Vec3 F_{0.0, 0.0, 0.0};
    Vec3 R_{0.0, 0.0, 0.0};
    Vec3 U_{0.0, 0.0, 0.0};
    Vec3 tmp_{0.0, 0.0, 0.0};
    Vec3 D_{0.0, 0.0, 0.0};
    std::vector<float> cs_;
    std::vector<float> cc_;
    std::vector<float> ca_;
    std::vector<float> ci_;
};

// A point held on one hit shape of one actor life.
struct HitHold {
    ConfirmedHitAttachment identity;
    std::uint8_t shape{};
    av::sim::HitShapeKind kind{};
    Vec3 local{};
};

// A confirmation without a player is a drill one and names only the actor.
// Binds a hit to the body part it struck: the server's exact anchor when it resolves on the
// drawn pose, else the nearest shape of the hit zone. Empty without a matching actor life.
struct HitBinding {
    HitHold hold;
    Vec3 point{};
};
[[nodiscard]] std::optional<HitBinding> bind_hit(std::span<const ActorHitPose> poses,
    std::uint32_t actor, const std::optional<ConfirmedHitAttachment>& confirmed,
    const std::optional<av::net::HitAnchorMetadata>& exact, av::sim::HitZone zone, Vec3 point,
    Vec3 camera);

// The held point on the current pose, empty once the actor or that life is gone.
[[nodiscard]] std::optional<Vec3> held_point(std::span<const ActorHitPose> poses, const HitHold& hold);

// Keeps the particles of every bound hit on their body part.
class HitAnchors {
public:
    // Call once a frame before spawning. Lets go of actors that are gone or respawned.
    void follow(std::span<const ActorHitPose> poses, std::span<ImpactEmitters* const> emitters);
    // The particle anchor of a binding made against this frame's poses.
    [[nodiscard]] std::uint64_t anchor(std::span<const ActorHitPose> poses, const HitHold& hold);
    void clear() { held_.clear(); }

private:
    struct Held {
        ConfirmedHitAttachment identity;
        av::sim::HitShapeKind kind{};
        Vec3 center{};
        glm::dquat orientation{1, 0, 0, 0};
    };
    std::map<std::uint64_t, Held> held_;
};

} // namespace aimval
