#pragma once

// Hush's ability effects in the world and on her screen, driven by the sim state.
// The player is in the private overlay; the public build draws nothing.
#include "av/sim/abilities.hpp"

#include <d3d11.h>
#include <glm/mat4x4.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

namespace av {
struct MapCamera;
}
namespace av::sim {
class ProjectileWorld;
}

namespace aimval {

// Server time for effects between snapshots. Late or bunched packets never move it back.
class HushWorldClock {
public:
    double advance(std::int64_t server_tick, double seconds)
    {
        if (server_tick != server_) {
            server_ = server_tick;
            at_ = seconds;
        }
        const double now = static_cast<double>(server_tick)
            + std::clamp(seconds - at_, 0.0, .1) * av::sim::tick_rate;
        // A large step back is a new session, not a late packet.
        shown_ = now < shown_ - .5 * av::sim::tick_rate ? now : (std::max)(shown_, now);
        return shown_;
    }

private:
    std::int64_t server_{-1};
    double at_{}, shown_{};
};

// A body somebody else sees her abilities on, as posed in the last draw.
struct HushBody {
    unsigned id{};
    bool pulled{};              // on its way to the middle of a Displacement
    bool lifted{};              // held in the air by her ultimate
    std::int64_t dashAt{-1};    // Hush herself, dashing
    glm::mat4 splitter{1}, spine2{1}, head{1}; // bone to world, in the rig's centimetres
};

class HushWorldFx {
public:
    // `dir` holds descriptor.json, hush.vfx.json, hush.vfx.bin and the textures. Throws when unreadable.
    HushWorldFx(ID3D11Device*, const std::filesystem::path& dir);
    ~HushWorldFx();
    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*, unsigned width,
              unsigned height, const av::MapCamera&, std::int64_t tick,
              std::span<const av::sim::HushWorld> seats, // the viewer first: only they see screen effects
              std::span<const HushBody> bodies = {},
              const av::sim::ProjectileWorld* solid = nullptr); // finds the ground and what a die hit
    void reset();
    // Effects drawn by the last call, for tests.
    [[nodiscard]] std::size_t drawn() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aimval
