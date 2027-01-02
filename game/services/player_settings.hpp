#pragma once

#include "chat_settings.hpp"
#include "video_settings.hpp"
#include "tracer_settings.hpp"

#include <filesystem>
#include <algorithm>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace aimval {

// Flash remains an internal route for the training effect.
enum class HeadshotEffect { flash, blood, sparks };
enum class MovementHudMode { off, hud, pacer };
inline constexpr std::array movement_hud_mode_names{"off", "hud", "pacer"};

enum class ShotGraphMode { off, graph, numbers };
inline constexpr std::array shot_graph_mode_names{"off", "graph", "numbers"};
// openVaim 1.5.0 Performance counter modes (app/frame-meter.js:29-32 @91eb5be).
inline constexpr std::array performance_counter_names{"off", "on", "details"};

struct AngleAidSettings {
    bool kill_order{}, height_tick{}, wall_lines{}, next_bot_xray{};
    [[nodiscard]] bool any() const
    {
        return kill_order || height_tick || next_bot_xray;
    }
    [[nodiscard]] bool operator==(const AngleAidSettings&) const = default;
};

struct AngleAidPresets {
    AngleAidSettings easy;
    AngleAidSettings other;
    [[nodiscard]] bool operator==(const AngleAidPresets&) const = default;
};

// port: app/site/next/js/OkAdunfX.js:950 (rs, ao, Vi, Wi) @91eb5be
[[nodiscard]] inline constexpr AngleAidPresets angle_aids_preset(std::string_view preset) noexcept
{
    constexpr AngleAidSettings all_off{false, false, false, false};
    constexpr AngleAidSettings all_on{true, true, false, true};
    constexpr AngleAidSettings easy_default{true, true, false, false};
    if (preset == "off") return {all_off, all_off};
    if (preset == "all") return {all_on, all_on};
    if (preset == "hard") return {all_off, all_on};
    return {easy_default, all_off};
}

[[nodiscard]] inline constexpr HeadshotEffect parse_headshot_effect(std::string_view value) noexcept
{
    if (value == "blood") return HeadshotEffect::blood;
    return HeadshotEffect::sparks;
}

[[nodiscard]] inline constexpr const char* headshot_effect_name(HeadshotEffect effect) noexcept
{
    if (effect == HeadshotEffect::blood) return "blood";
    return "sparks";
}

struct PlayerSettings {
    bool welcome_seen{};
    std::string welcome_news_version;
    // Per drill buy menu picks (upstream drill-loadout-v1).
    nlohmann::json drill_loadouts = nlohmann::json::object();
    double sensitivity{1};
    double ads{1};
    double scope{1};
    int dpi{800};
    int monitor{1};
    int cap{};
    bool limit_fps_background{true};
    int max_fps_background{30};
    int reflex{2}; // Reflex On + boost; AMD Anti-Lag 2 maps either nonzero mode to On.
    bool frame_warp{};
    bool show_network_rtt{true};
    // Discord Rich Presence (Playing AimVal). Silent when Discord is not running.
    bool discord_presence{true};
    bool share_ranked_replays{false};
    bool preaim_analysis{true};
    bool show_packet_loss{false};
    ShotGraphMode shot_graph{ShotGraphMode::off};
    std::uint32_t chat_name_rgb{};
    bool keep_match_chat_visible{};
    ChatSettings chat;
    MovementHudMode movement_hud{MovementHudMode::off};
    AngleAidSettings easy_angle_aids{angle_aids_preset("easy").easy};
    AngleAidSettings angle_aids{angle_aids_preset("easy").other};
    int network_buffering{0}; // 0 = Minimum (1 tick), 1 = Moderate (2 ticks), 2 = Maximum (4 ticks).
    int anti_aliasing{};
    int anisotropic_filtering{1};
    bool valorant_lighting{false};
    bool skybox{true};
    bool shadow_cascades{true};
    bool ssao{true};
    bool map_vfx{true};
    float map_vfx_density{1};
    int agent_shadows{1};
    // openVaim 1.5.0 potato split, see video_settings.hpp.
    bool few_map_lamps{false};
    bool flat_map_textures{false};
    bool map_culling{true};
    bool profile_passes{false};
    bool bot_ragdoll{true};
    bool sun_shadows{true};
    // openVaim 1.5.0 Interface mode (es-ui-mode) and Compatibility preset
    // (port: app/interface-mode.js, app/video-settings.js:8-48 @ 91eb5be).
    InterfaceMode interface_mode{InterfaceMode::enhanced};
    GraphicsPreset graphics_preset{GraphicsPreset::balanced};
    std::optional<CompatPrevious> compat_prev;
    // openVaim 1.5.0 3D render scale, see video_settings.hpp. 1 is native.
    double render_scale{render_scale_default};
    // openVaim Video Aspect ratio method (fill, letterbox, valorant), Screen scaling
    // (stretch, fit) and Resolution; resolution_width 0 is native.
    std::string aspect_method{"fill"};
    std::string screen_scaling{"stretch"};
    unsigned resolution_width{}, resolution_height{};
    // openVaim 1.5.0 Performance counter (aim-frame-meter-v2 and
    // aim-frame-meter-mode): 0 off, 1 on, 2 on plus details. On by default.
    int performance_counter{1};
    bool borderless{true};
    // Exclusive fullscreen. Always saved with borderless on, which older builds understand.
    bool fullscreen{};
    // VALORANT settings import: bUseVSync, InvertMouse and DefaultToWalk.
    bool vsync{false};
    bool invert_mouse_y{false};
    bool default_to_walk{false};
    bool ads_toggle{true};
    std::optional<bool> sniper_ads_toggle;
    bool scope_zoom_key_only{false};
    bool auto_rescope_sniper{false};
    bool crouch_toggle{false};
    bool skip_death_cam = false;
    // Mouse wheel jump: 0 off, 1 wheel up, 2 wheel down, 3 both directions.
    int scroll_jump{0};
    // Mouse wheel cycles through the held weapon slots.
    bool scroll_cycle{true};
    bool auto_equip_strongest{false};
    bool auto_equip_skip_melee{false};
    bool left_handed{false};
    bool killBanner{true};
    bool minimap_rotates{false};
    // VALORANT: Keep Player Centered (MinimapTranslates), off shows the whole map.
    bool minimap_centered{true};
    // VALORANT MinimapSize, 0.8 to 1.2. 1.1 is the game default and the 190 px circle.
    float minimap_size{1.1f};
    bool minimap_vision_cones{true};
    bool minimap_drill_enemies{false};
    float minimap_zoom{.9f};
    TracerSettings tracers;
    HeadshotEffect headshot_effect{HeadshotEffect::sparks};
    float volume{1};
    float announcer_volume{1};
    bool streak_announcements{true};
    bool match_title_sound{false};
    float ambience_volume{1};
    int rank{};
    std::string duel_map{"ascent"};
    std::string duel_weapon{"vandal"};
    int duel_bot_rank{};
    // Server choices are kept apart: friends default to Official (0), bots to This PC (0).
    int duel_friend_server{};
    int duel_bot_server{};
    int duel_color{};
    std::string duel_agent{"vulcan"};
    std::string duel_name{"Player"};
    // "valorant" applies data/rulesets/valorant.json over upstream movement.
    std::string movement_ruleset{"valorant"};
    bool kayo_tint{true};
    bool kayo_arms{true};
    std::filesystem::path profile_directory;
    // 0 = Red (Default), 1 = Purple (Tritanopia), 2 = Yellow (Deuteranopia), 3 = Yellow (Protanopia).
    int enemy_highlight{};
    std::vector<std::string> favorites;
    nlohmann::json crosshair = nlohmann::json::object();
    nlohmann::json binds = nlohmann::json::object();
};

[[nodiscard]] inline bool uses_sniper_aim_mode(std::string_view weapon)
{
    // BattleRifle overrides Gun_Zoomable::GetUseHoldInput to use the ADS setting.
    return weapon == "operator" || weapon == "marshal" || weapon == "outlaw" || weapon == "tourdeforce";
}

[[nodiscard]] inline bool aim_mode_toggles(const PlayerSettings& settings, std::string_view weapon)
{
    return uses_sniper_aim_mode(weapon) ? settings.sniper_ads_toggle.value_or(settings.ads_toggle)
                                        : settings.ads_toggle;
}

[[nodiscard]] inline bool scope_zoom_key_bound(const PlayerSettings& settings)
{
    const auto it = settings.binds.find("adsZoom2");
    if (it == settings.binds.end() || !it->is_array()) return false;
    return std::ranges::any_of(*it, [](const auto& key) {
        return key.is_number_integer() && key.template get<int>() > 0;
    });
}

[[nodiscard]] inline VideoSplitSettings video_split_settings(const PlayerSettings& settings)
{
    return {settings.few_map_lamps, settings.flat_map_textures, settings.map_culling,
            settings.bot_ragdoll, settings.sun_shadows};
}

// port: app/video-settings.js:8-48 and app/site/next/js/BiMsX6Xn.js:19 @ 91eb5be
[[nodiscard]] inline constexpr bool matches_compat_choices(const PlayerSettings& settings) noexcept
{
    return !settings.sun_shadows && settings.anti_aliasing == 0 && settings.few_map_lamps &&
           settings.map_culling && settings.interface_mode == InterfaceMode::performance;
}

[[nodiscard]] inline constexpr GraphicsPreset effective_graphics_preset(
    const PlayerSettings& settings) noexcept
{
    switch (settings.graphics_preset) {
    case GraphicsPreset::compat:
        return matches_compat_choices(settings) ? GraphicsPreset::compat : GraphicsPreset::custom;
    case GraphicsPreset::performance:
        return !settings.sun_shadows ? GraphicsPreset::performance : GraphicsPreset::custom;
    case GraphicsPreset::balanced:
        return settings.sun_shadows ? GraphicsPreset::balanced : GraphicsPreset::custom;
    case GraphicsPreset::quality:
        return settings.sun_shadows ? GraphicsPreset::quality : GraphicsPreset::custom;
    case GraphicsPreset::custom:
        return GraphicsPreset::custom;
    }
    return GraphicsPreset::custom;
}

inline void apply_graphics_preset(PlayerSettings& settings, GraphicsPreset preset) noexcept
{
    if (preset == GraphicsPreset::compat) {
        if (!settings.compat_prev) {
            settings.compat_prev = CompatPrevious{
                settings.map_culling,
                settings.interface_mode,
                settings.anti_aliasing,
                settings.few_map_lamps,
            };
        }
        settings.sun_shadows = false;
        settings.shadow_cascades = false;
        settings.ssao = false;
        settings.map_vfx = false;
        settings.anti_aliasing = 0;
        settings.few_map_lamps = true;
        settings.map_culling = true;
        settings.interface_mode = InterfaceMode::performance;
        settings.graphics_preset = GraphicsPreset::compat;
        return;
    }
    if (preset == GraphicsPreset::performance || preset == GraphicsPreset::balanced ||
        preset == GraphicsPreset::quality) {
        const bool high = (preset != GraphicsPreset::performance);
        settings.sun_shadows = high;
        settings.shadow_cascades = high;
        settings.ssao = high;
        settings.map_vfx = high;
        if (settings.compat_prev) {
            const auto prev = *settings.compat_prev;
            settings.compat_prev.reset();
            if (settings.map_culling) {
                settings.map_culling = prev.map_culling;
            }
            if (settings.interface_mode == InterfaceMode::performance) {
                settings.interface_mode = prev.interface_mode;
            }
            if (settings.anti_aliasing == 0) {
                settings.anti_aliasing = prev.anti_aliasing;
            }
            if (settings.few_map_lamps) {
                settings.few_map_lamps = prev.few_map_lamps;
            }
        }
        settings.graphics_preset = preset;
    }
}

// Developer-only compile-time rollback switch (0 = Competitive Low active, 1 = legacy controls).
#ifndef AV_COMPETITIVE_LOW_LEGACY_LIGHTING
#define AV_COMPETITIVE_LOW_LEGACY_LIGHTING 0
#endif

// Production UI cannot select the legacy openVaim lighting controls. Keep the
// underlying fields and old preset code for developer rollback.
inline constexpr bool legacy_video_controls_enabled = (AV_COMPETITIVE_LOW_LEGACY_LIGHTING != 0);

// Candidate profile: preserve authored map textures, VFX, per-map original skybox and baked lighting.
// Values are provisional until the Windows visual regression gate passes.
inline void enforce_competitive_lighting(PlayerSettings& s) noexcept
{
    if constexpr (!legacy_video_controls_enabled) {
        s.valorant_lighting = true;
        s.skybox = true; // Enables per-map Valorant skybox from data/map-skyboxes.json.
        s.shadow_cascades = false;
        s.ssao = false;
        s.few_map_lamps = false; // Do not discard authored lights by camera distance.
        s.flat_map_textures = false;
        s.map_culling = true;
        s.sun_shadows = false;
        s.map_vfx = true;
        s.map_vfx_density = 1.f;
        s.agent_shadows = 0;
        s.profile_passes = false;
        s.graphics_preset = GraphicsPreset::custom;
        s.compat_prev.reset();
    }
}

inline void apply_competitive_low_profile(PlayerSettings& s) noexcept
{
    enforce_competitive_lighting(s);
    s.anti_aliasing = 0;
    s.anisotropic_filtering = 1;
    s.render_scale = 1.;
    s.vsync = false;
}

inline constexpr int network_buffering_ticks(int mode)
{
    if (mode == 1) return 2;
    if (mode == 2) return 4;
    return 1;
}

[[nodiscard]] inline bool valid_movement_ruleset(std::string_view name)
{
    return name == "valorant" || name == "upstream";
}

// A launch flag can pick a movement ruleset for this session. It never joins
// the saved settings, so the next launch keeps the player's own choice.
[[nodiscard]] inline std::string movement_ruleset_for_session(
    const PlayerSettings& saved, const std::optional<std::string>& session = {})
{
    return session && valid_movement_ruleset(*session) ? *session : saved.movement_ruleset;
}

std::filesystem::path player_settings_path();
int parse_fps_limit(std::string_view text, int current, int minimum);
PlayerSettings load_player_settings(const std::filesystem::path&, PlayerSettings defaults);
void save_player_settings(const std::filesystem::path&, const PlayerSettings&);
void save_player_json(const std::filesystem::path&, const nlohmann::json&);

[[nodiscard]] std::string keybind_character(unsigned key);

[[nodiscard]] inline std::string hud_keybind_label(
    const nlohmann::json& binds, std::string_view action, std::string_view fallback)
{
    const auto it = binds.find(std::string(action));
    if (it == binds.end() || !it->is_array()) return std::string(fallback);
    const auto slot = std::ranges::find_if(*it, [](const auto& key) {
        return key.is_number_integer() && key > 0 && key <= 258;
    });
    if (slot == it->end()) return std::string(fallback);
    const unsigned vk = slot->get<unsigned>();
    if (auto character = keybind_character(vk); !character.empty()) return character;
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        return std::string(1, static_cast<char>(vk));
    }
    switch (vk) {
    case 0x01: return "M1";
    case 0x02: return "M2";
    case 0x04: return "M3";
    case 0x05: return "M4";
    case 0x06: return "M5";
    case 255: return "WU";
    case 256: return "WD";
    case 257: return "WL";
    case 258: return "WR";
    case 0x08: return "BKSP";
    case 0x09: return "TAB";
    case 0x0D: return "ENT";
    case 0x14: return "CAPS";
    case 0x20: return "SPC";
    case 0xA0:
    case 0x10: return "SHF";
    case 0xA1: return "RSHF";
    case 0xA2:
    case 0x11: return "CTL";
    case 0xA3: return "RCTL";
    case 0xA4:
    case 0x12: return "ALT";
    case 0xA5: return "RALT";
    case 0xA6: return "BACK";
    case 0xA7: return "FWD";
    case 0xC0: return "~";
    case 0xBD: return "-";
    case 0xBB: return "=";
    default: return std::string(fallback);
    }
}

}
