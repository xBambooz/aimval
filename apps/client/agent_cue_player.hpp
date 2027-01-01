#pragma once

#include <vfx/system.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11DepthStencilView;
struct ID3D11RenderTargetView;

namespace av {
struct MapCamera;
namespace vfx { struct MapCueFrame; }
}

namespace aimval {

[[nodiscard]] std::jthread prewarm_agent_cue_shaders(const std::filesystem::path& root);

class AgentCuePlayer {
public:
    AgentCuePlayer(ID3D11Device*, const std::filesystem::path& dir, std::string_view kit);
    ~AgentCuePlayer();

    // Returns true when the tick moved back and previous cues were cleared.
    bool begin(std::int64_t tick);
    void reset();
    void want(std::string_view name, std::size_t owner, bool enemy, std::int64_t born,
              const glm::mat4& transform, bool held = false, bool camera = false);
    // An attachment can keep moving while its effects drain after the stop.
    void follow(std::string_view name, std::size_t owner, const glm::mat4& transform);
    // The far end of a beam in world meters. A beam without one is not drawn.
    void aim(std::string_view name, std::size_t owner, const glm::vec3& end);

    // Removes an effect and its particles at once, as destroying its component does.
    void drop(std::string_view name, std::size_t owner);

    using Attachments = std::function<void(const av::vfx::Cue&, std::size_t owner, std::vector<av::vfx::Cue>&)>;
    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
              unsigned width, unsigned height, const av::MapCamera&, const Attachments& = {},
              const av::vfx::RayQuery& = {});
    // Draw stateless world cues. Anchors are converted from world to view space in place.
    void draw_world(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                    unsigned width, unsigned height, const av::MapCamera&, float seconds,
                    std::span<av::vfx::Cue>, const av::vfx::MapCueFrame* light = nullptr);
    // Stateless camera-space source cues after the viewmodel, before the HUD.
    // Their anchors already include the source-to-camera transform.
    void draw_camera(ID3D11DeviceContext*, ID3D11RenderTargetView*, unsigned width, unsigned height,
                     const av::MapCamera&, float fov_16_9, float seconds, std::span<const av::vfx::Cue>);
    [[nodiscard]] std::size_t drawn() const noexcept;
    [[nodiscard]] bool has_beam_cue(std::string_view name, bool enemy) const;
    [[nodiscard]] static const glm::mat4& basis() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aimval
