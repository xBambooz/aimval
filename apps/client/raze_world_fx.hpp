#pragma once

#include "av/sim/abilities.hpp"

#include <glm/mat4x4.hpp>

#include <array>
#include <filesystem>
#include <memory>
#include <span>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11DepthStencilView;
struct ID3D11RenderTargetView;

namespace av {
struct MapCamera;
}

namespace aimval {

struct RazeWorld {
    bool active{};
    std::optional<av::sim::RazeSatchel> satchel;
    std::optional<av::sim::RazeRocket> rocket;
    std::optional<av::sim::Vec3> satchel_blast;
    std::optional<av::sim::Vec3> rocket_blast;
    std::int64_t satchel_blast_at{-1};
    std::int64_t rocket_blast_at{-1};
    bool armed_blast{};
    std::optional<av::sim::RazeLaunch> launch;
    std::optional<av::sim::Vec3> launch_origin;
    std::array<std::optional<glm::mat4>, 3> launch_bones; // left foot, right knee, spine
};

class RazeWorldFx {
public:
    RazeWorldFx(ID3D11Device*, const std::filesystem::path&);
    ~RazeWorldFx();

    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*, unsigned,
              unsigned, const av::MapCamera&, std::int64_t tick, std::int64_t source_tick,
              std::span<const RazeWorld> seats);
    void reset();
    [[nodiscard]] std::size_t drawn() const noexcept;
    [[nodiscard]] bool loaded() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aimval
