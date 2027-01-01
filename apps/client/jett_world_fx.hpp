#pragma once

#include "av/sim/abilities.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11DepthStencilView;
struct ID3D11RenderTargetView;

namespace av {
struct MapCamera;
namespace sim { class ProjectileWorld; }
}

namespace aimval {

struct JettCloud {
    av::sim::Vec3 position{};
    av::sim::Vec3 velocity{}; // Only read in flight.
    std::int64_t born = -1; // Landing tick, or throw tick in flight.
    std::int64_t life = 0;
    std::int64_t warning = 0; // How long before the end the cloud announces it.
    bool enemy = false;
    bool flying = false;
};

class JettWorldFx {
public:
    JettWorldFx(ID3D11Device*, const std::filesystem::path& dir);
    ~JettWorldFx();

    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*, unsigned width,
              unsigned height, const av::MapCamera&, std::int64_t tick, std::span<const JettCloud>,
              const av::sim::ProjectileWorld* = nullptr);
    void reset();
    [[nodiscard]] std::size_t drawn() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aimval
