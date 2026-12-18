#pragma once

#include "ability_screen_fx.hpp"
#include "player_settings.hpp"
#include "shot_error_graph.hpp"
#include "movement_feedback.hpp"
#include "angle_aids.hpp"
#include "killfeed.hpp"
#include "scoreboard.hpp"

#include "av/core/file_layers.hpp"
#include "av/sim/abilities.hpp"
#include "av/sim/drill_round.hpp"

#include <array>
#include <algorithm>
#include <cstdint>
#include <d3d11.h>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>

struct ImGuiContext;
struct ImFont;
struct ImDrawList;

namespace aimval {

struct MinimapMarker {
    float x{};
    float z{};
    bool enemy{true};
    int order{}; // 1-based kill order from RouteSession; 0 when unset.
};

struct MinimapPulse {
    float x{};
    float z{};
    float radius_meters{0.f};
    float age_seconds{0.f};
    bool enemy{false};
    bool death_icon{false};
};

struct AbilitySlotHud {
    int charges{};
    int max_charges{1};
    bool available{};
    bool active{};
    bool primed{};
    std::string key{"C"};
};

enum class HudPortraitKind : std::uint8_t { none, jett, neon, chamber, reyna, kayo, bot, iso, raze };

struct HudPortrait {
    HudPortraitKind kind{HudPortraitKind::none};
    bool alive{true};
    // 0..7 Vulcan KAY/O portrait, -1 for the stock agent portrait.
    int color{-1};
};

[[nodiscard]] constexpr HudPortraitKind portrait_for_agent(av::sim::AgentId agent) noexcept
{
    switch (agent) {
    case av::sim::AgentId::jett: return HudPortraitKind::jett;
    case av::sim::AgentId::neon: return HudPortraitKind::neon;
    case av::sim::AgentId::chamber: return HudPortraitKind::chamber;
    case av::sim::AgentId::reyna: return HudPortraitKind::reyna;
    case av::sim::AgentId::iso: return HudPortraitKind::iso;
    case av::sim::AgentId::raze: return HudPortraitKind::raze;
    case av::sim::AgentId::none: return HudPortraitKind::none;
    }
    return HudPortraitKind::none;
}

[[nodiscard]] constexpr int drill_enemy_portrait_count(
    int alive_bots, bool has_bots, bool unlimited_spawns, bool any_target_remains) noexcept
{
    if (!any_target_remains) {
        return 0;
    }
    if (!has_bots || unlimited_spawns) {
        return 5;
    }
    return std::clamp(alive_bots, 0, 5);
}

struct WeaponSlotHud {
    std::string weapon_id;
    std::string display_name;
    std::string skin_name;
    std::string keybind;
    bool equipped{};
};

struct WaveHudText {
    std::string label, value, sub;
};
[[nodiscard]] WaveHudText wave_hud_text(const av::sim::DrillWaves& waves);
struct AbilityBarLayout {
    float row_left;
    float pitch;
    float slot;
    float icon_size;
    float charge_width;
    float charge_height;
    float icon_cy;
    float charge_top;
    float key_cy;
    float pip_cy;

    [[nodiscard]] constexpr float slot_cx(int index) const noexcept
    {
        return row_left + (static_cast<float>(index) + .5f) * pitch;
    }
};

[[nodiscard]] constexpr AbilityBarLayout ability_bar_layout(
    unsigned width, unsigned height, bool legacy = false) noexcept
{
    const float bottom = static_cast<float>(height);
    const float scale = bottom / 1080.f;
    const float pitch = (legacy ? 108.f : 113.f) * scale;
    return {static_cast<float>(width) * .5f - 2.f * pitch,
            pitch, (legacy ? 108.f : 93.f) * scale, 45.f * scale, 96.f * scale, 20.f * scale,
            bottom - (legacy ? 111.f : 62.f) * scale,
            bottom - (legacy ? 86.f : 38.f) * scale,
            bottom - (legacy ? 49.f : 14.f) * scale,
            bottom - (legacy ? 64.f : 28.f) * scale};
}

struct ChatHudLine {
    std::string name;
    std::string text;
    int color{}; // Duel seat color index, 0 to 7.
    float age{}; // Seconds since it arrived.
    bool you{};
};

struct IngameHudData {
    ScoreboardHud scoreboard;
    bool active{};
    bool minimap_rotates{false};
    bool minimap_centered{true};
    bool blinded{};
    float minimap_size{1.1f};
    bool minimap_cones{true};
    float minimap_zoom{1.5f};
    std::string self_agent{"kayo"};
    std::string enemy_agent{"kayo"};
    int self_color{-1};
    int enemy_color{-1};
    int enemy_highlight{};
    std::vector<KillFeedRow> killfeed;
    bool dead{};
    ShotGraphMode shot_graph_mode{};
    ShotErrorGraph shot_errors;
    MovementHudMode movement_hud{};
    MovementFeedback movement_feedback;
    std::array<bool, 9> movement_keys{};
    BotOrderHud bot_order;
    unsigned order_total{}, order_done{};
    std::optional<HeightTick> height_tick;
    std::optional<std::array<float, 2>> guide_ndc;
    float guide_alpha{};
    std::string map_id;
    float player_x{};
    float player_z{};
    float player_yaw{};
    std::vector<MinimapMarker> markers;
    std::vector<MinimapPulse> pulses;

    enum class ArmorType { none, light, heavy };

    std::optional<int> health;
    std::optional<int> armor;
    ArmorType armor_type{ArmorType::none};
    int magazine{};
    int reserve{};
    bool is_melee{};

    double timer_seconds{};
    // Kill Contract and Counter Raze overlays (special drills only).
    std::optional<av::sim::DrillSpecialView> special;
    std::array<float, 2> hold_offset{}; // Hold dot NDC in half-height units.
    float hold_radius{}; // Hold dot radius in half-height units, 0 when hidden.
    std::optional<av::sim::DrillWaves> waves;
    int left_score{};
    int right_score{};
    bool show_scores{};
    std::vector<HudPortrait> ally_portraits;
    std::vector<HudPortrait> enemy_portraits;

    av::sim::AgentId agent{av::sim::AgentId::none};
    bool abilities_enabled{};
    std::array<AbilitySlotHud, 4> abilities;
    // Reyna: live soul orbs, the soonest expiry, and health above 100.
    int soul_orbs{};
    double soul_soonest_seconds{};
    float overheal{};
    // Iso: live Double Tap orbs, the soonest expiry, and the one hit shield.
    int iso_orbs{};
    double iso_orb_soonest_seconds{};
    bool iso_shield{};
    // Tailwind, Dismiss, Devour and Iso shield edges, drawn under the HUD.
    AbilityScreenFxInput screen_fx;

    // Top to bottom: melee, secondary, primary (empty slots omitted).
    std::vector<WeaponSlotHud> weapons;
    double hud_time_seconds{};
    double last_slot_change_seconds{-10.0};
    // Bound Use key and rope prompt, empty when no grab or drop is available.
    std::string rope_key;
    std::string rope_action;
    // In-match all chat, oldest first, and the open input line.
    std::vector<ChatHudLine> chat;
    bool chat_open{};
    std::string chat_input;
};

// In-game HUD: top-left centred minimap (from content/maps/<id>.pack), top-center
// timer and score wings, and bottom-center health, ability bar and ammo readout.
class IngameHud {
public:
    IngameHud(ID3D11Device*, const std::filesystem::path& root);
    ~IngameHud();
    IngameHud(const IngameHud&) = delete;
    IngameHud& operator=(const IngameHud&) = delete;

    void set_map(std::string_view map_id);
    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, unsigned width, unsigned height,
              const IngameHudData&);

private:
    struct Sprite {
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
        unsigned width{}, height{};
    };
    struct SpriteConstants {
        std::array<float, 4> rect{};
        std::array<float, 4> tint{};
        std::array<float, 4> xform{}; // x = cos(angle), y = sin(angle)
    };
    struct MinimapConstants {
        std::array<float, 4> rect{};      // center x, center y, half w, half h (NDC)
        std::array<float, 4> player_uv{}; // u0, v0, cos(rotation), sin(rotation)
        std::array<float, 4> scale_uv{};  // UV radius, facing x/y, cone radius
        std::array<float, 4> mode{};      // fixed layout, cone origin x/y (local), cones on
    };

    void load_sprites();
    bool load_sprite(const std::filesystem::path& file, Sprite& out);
    void draw_sprite(ID3D11DeviceContext*, const Sprite&, std::array<float, 4> rect_px,
                     unsigned screen_w, unsigned screen_h, std::array<float, 4> tint,
                     float angle_rad = 0.f, bool flip_x = false);
    void draw_minimap(ID3D11DeviceContext*, unsigned width, unsigned height,
                      const IngameHudData&, float scale);
    void draw_killfeed(ImDrawList*, ImFont*, const IngameHudData&, unsigned width, unsigned height,
                       float scale);
    const Sprite* killfeed_portrait(const std::string& agent, int color);
    const Sprite* scoreboard_portrait(const std::string& agent, int color);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    std::filesystem::path root_;
    av::FileLayers layers_;

    ImGuiContext* imgui_{};
    ImFont* font_big_{};
    ImFont* font_med_{};
    ImFont* font_small_{};
    ImFont* roster_regular_{};
    ImFont* roster_medium_{};

    Microsoft::WRL::ComPtr<ID3D11VertexShader> sprite_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> sprite_ps_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> minimap_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> minimap_ps_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> sprite_cb_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> minimap_cb_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> minimap_sampler_;

    Sprite ammo_icon_;
    Sprite player_arrow_;
    Sprite minimap_char_container_;
    Sprite minimap_dead_;
    Sprite bottom_outline_;
    Sprite bottom_separator_;
    Sprite charge_ornament_;
    Sprite top_ornament_;
    Sprite top_endpoint_;
    Sprite symbol_defenders_, symbol_attackers_;
    Sprite score_backing_;
    Sprite timer_center_;
    Sprite armor_shield_outline_;
    Sprite armor_shield_fill_;
    Sprite healthbar_;
    Sprite armor_icon_;
    // Indexed by HudPortraitKind: 0=jett, 1=neon, 2=chamber, 3=reyna, 4=kayo, 5=bot, 6=iso.
    std::array<Sprite, 8> portraits_;
    // Vulcan/glitched KAY/O portrait per picked color (ui/kayo_colors/kayo_<n>.png).
    std::array<Sprite, 8> kayo_colors_;
    Sprite weapon_ornament_;
    Sprite scoreboard_backer_;
    Sprite killfeed_point_, killfeed_headshot_, killfeed_wallpen_, killfeed_me_border_, killfeed_gradient_;
    std::unordered_map<std::string, Sprite> killfeed_portraits_;
    std::unordered_map<std::string, Sprite> scoreboard_portraits_;
    std::unordered_map<std::string, Sprite> killfeed_weapons_;
    std::unordered_map<std::string, Sprite> weapon_icons_;
    // charge_segs_[count - 1][idx] for count in 1..4.
    std::array<std::array<Sprite, 4>, 4> charge_segs_;
    // Indexed by [agent: 0=jett, 1=neon, 2=chamber, 3=reyna, 4=iso][slot: 0=C, 1=Q, 2=E, 3=X].
    std::array<std::array<Sprite, 4>, 6> ability_icons_;

    std::string loaded_map_;
    struct MinimapCallout {
        std::string name;
        float x, z;
        std::array<char, 2> site{};
    };
    std::vector<MinimapCallout> minimap_callouts_;
    float minimap_top() const { return minimap_callouts_.empty() ? 10.f : 39.f; }
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> map_srv_;
    double scale_u_{1.0}, offset_u_{0.0}, scale_v_{1.0}, offset_v_{0.0};
    bool has_map_{};
};

} // namespace aimval
