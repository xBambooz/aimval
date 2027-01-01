#pragma once

#include "av/assets/pack.hpp"
#include "rig.hpp"

#include <glm/mat4x4.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace av::vm {

struct SkinFxFrame {
    float seconds{};
    float ads{};
    float fire_seconds{-1.f};
    float reload_seconds{-1.f};
    float equip_seconds{-1.f};
    float inspect_seconds{-1.f};
    bool is_inspecting{};
    bool is_reloading{};
    bool melee_heavy{};
    unsigned melee_combo{};
    // The gun's offset from its settled aimed placement; the Headhunter dot rides it.
    glm::mat4 sight_motion{1};
};

// Renders skin-specific viewmodel overlays, outlines, lasers, familiars, and view-space reticles
// that sit outside the generic VFX descriptor pipeline.
class SkinFx {
public:
    static std::unique_ptr<SkinFx> create(
        ID3D11Device* gpu,
        const assets::Pack& pack,
        const std::filesystem::path& root,
        std::string_view id,
        const nlohmann::json& manifest,
        std::span<const std::byte> payload,
        const Rig& arms,
        const Rig& gun);

    ~SkinFx();

    void draw(
        ID3D11DeviceContext* context,
        const glm::mat4& projection,
        const glm::mat4& gun_mount,
        std::span<const glm::mat4> gw,
        std::span<const glm::mat4> aw,
        const SkinFxFrame& frame);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace av::vm
