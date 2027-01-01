#pragma once

#include "av/sim/abilities.hpp"

#include <glm/mat4x4.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11DepthStencilView;
struct ID3D11RenderTargetView;

namespace av {
struct MapCamera;
}

namespace aimval {

struct IsoActor {
    unsigned id{};
    av::sim::Vec3 feet{};
    double yaw{};
    std::optional<glm::mat4> castBone;
    std::int64_t focusAt = -1;
    std::int64_t focusUntil = -1;
    std::int64_t shieldAt = -1;
    std::int64_t breakAt = -1;
    std::int64_t castAt = -1;
    bool local{};
    bool alive = true;
    bool shield{};
};

[[nodiscard]] av::sim::Vec3 iso_orb_beam_target(const av::sim::IsoOrb&);

class IsoWorldFx {
public:
    IsoWorldFx(ID3D11Device*, const std::filesystem::path& dir);
    ~IsoWorldFx();

    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*, unsigned width,
              unsigned height, const av::MapCamera&, std::int64_t tick, std::span<const IsoActor>,
              std::span<const av::sim::IsoOrb> orbs = {});
    void reset();
    [[nodiscard]] std::size_t drawn() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aimval
