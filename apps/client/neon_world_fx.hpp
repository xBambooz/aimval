#pragma once

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11DepthStencilView;
struct ID3D11RenderTargetView;

namespace av {
struct MapCamera;
namespace vfx {
struct Cue;
}
}

namespace aimval {

struct NeonWorld {
    bool active{};
    bool high_gear{};
    bool sliding{};
    bool slide_ready{};
    // Drill supplies start ticks. Duels supplies flags and snapshot movement.
    std::int64_t gear_at{-1};
    std::int64_t slide_at{-1};
    glm::dvec3 feet{0};
    glm::dvec3 velocity{0};
    double yaw{};
    std::optional<glm::dvec2> slide_direction;
    std::optional<glm::mat4> view_hand;
    std::array<std::optional<glm::mat4>, 8> bones;
};

class NeonWorldFx {
public:
    NeonWorldFx(ID3D11Device*, const std::filesystem::path&);
    ~NeonWorldFx();

    [[nodiscard]] static std::span<const std::string_view> bone_names() noexcept;
    using ObserveCue = std::function<void(const av::vfx::Cue&)>;
    // Seats are the viewer and the opponent, in that order.
    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*, unsigned width,
              unsigned height, const av::MapCamera&, std::int64_t tick, std::span<const NeonWorld> seats,
              const ObserveCue& observe = {});
    void reset();
    [[nodiscard]] std::size_t drawn() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aimval
