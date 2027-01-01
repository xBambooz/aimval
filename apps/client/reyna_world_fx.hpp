#pragma once

#include "av/sim/abilities.hpp"

#include <glm/mat4x4.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11DepthStencilView;
struct ID3D11RenderTargetView;

namespace av {
struct MapCamera;
}

namespace aimval {

struct ReynaWorld {
    bool active{};
    std::vector<av::sim::ReynaOrb> orbs;
    std::optional<std::uint32_t> aimed; // the orb an ability would use now
    std::int64_t orb_life{};
    std::int64_t devour{-1}; // start tick, or -1 when she is not healing
    std::int64_t devour_until{};
    av::sim::Vec3 heal_point{};
    std::int64_t dismiss{-1}; // start tick of the last one
    std::int64_t dismiss_until{};
    av::sim::Vec3 center{}, feet{}; // her body
    // Online a Devour is only seen as a spent charge and an orb gone early. Zero reads `devour` instead.
    std::int64_t devour_life{};
    int charges{};
    std::optional<glm::mat4> spine, head, hand; // posed bones, when others see her
};

class ReynaWorldFx {
public:
    ReynaWorldFx(ID3D11Device*, const std::filesystem::path&);
    ~ReynaWorldFx();

    // Seats are the viewer, then the opponent.
    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*, unsigned width,
              unsigned height, const av::MapCamera&, std::int64_t tick, std::int64_t source_tick,
              std::span<const ReynaWorld> seats);
    void reset();
    [[nodiscard]] std::size_t drawn() const noexcept;
    [[nodiscard]] bool loaded() const noexcept;
    [[nodiscard]] bool owns_devour_beam() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aimval
