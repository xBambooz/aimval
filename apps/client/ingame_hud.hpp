#pragma once

#include "ability_screen_fx.hpp"
#include "player_settings.hpp"
#include "shot_error_graph.hpp"
#include "movement_feedback.hpp"
#include "angle_aids.hpp"
#include "hud_render_cache.hpp"
#include "killfeed.hpp"
#include "match_title.hpp"
#include "chat_hud.hpp"
#include "match_chat_history.hpp"
#include "minimap_math.hpp"
#include "scoreboard.hpp"
#include "spectator_hud.hpp"

#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"
#include "av/sim/abilities.hpp"
#include "av/sim/drill_round.hpp"

#include <array>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <d3d11.h>
#include <filesystem>
#include <format>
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
    std::string agent_id;
    int agent_color{-1};
};

inline void hide_enemy_markers(std::vector<MinimapMarker>& markers)
{
    std::erase_if(markers, [](const MinimapMarker& marker) { return marker.enemy; });
}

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

enum class HudPortraitKind : std::uint8_t { none, jett, neon, chamber, reyna, kayo, bot, iso, raze, hush };

struct HudPortrait {
    HudPortraitKind kind{HudPortraitKind::none};
    bool alive{true};
    // 0..7 Vulcan KAY/O portrait, -1 for the stock agent portrait.
    int color{-1};
    // Optional explicit agent id ("vulcan", "kayo", "astra", ..., "yoru") for Duel agent picks.
    std::string agent_id;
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
    if (av::sim::agent_name(agent) == "hush") return HudPortraitKind::hush;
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

[[nodiscard]] MatchTitle wave_hud_text(const av::sim::DrillWaves& waves);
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
    float divider_y;
    float outline_top;
    float low_state_bottom;  // top of the outline's bottom line (texture row 55)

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
    const float charge_top = bottom - (legacy ? 86.f : 40.f) * scale;
    const float divider_y = legacy ? charge_top : bottom - 75.f * scale;
    return {static_cast<float>(width) * .5f - 2.f * pitch,
            pitch, (legacy ? 108.f : 93.f) * scale, 45.f * scale, 96.f * scale, 20.f * scale,
            bottom - (legacy ? 111.f : 62.f) * scale,
            charge_top,
            bottom - (legacy ? 49.f : 14.f) * scale,
            bottom - (legacy ? 64.f : 28.f) * scale,
            divider_y,
            // The outline brush's horizontal stroke starts five rows below its top.
            legacy ? charge_top : divider_y - 5.f * scale,
            (legacy ? charge_top : divider_y - 5.f * scale) + 55.f * scale};
}

struct ChatHudLine {
    std::string name;
    std::string text;
    std::uint32_t name_rgb{};
    float age{};
    bool you{};
    MatchChatScope scope{};
    MatchChatHistoryKey history_key{};
    std::string sender, source, reply_name, reply_text, duel_code, server_code, server_label;
    bool notice{}, warning{}, collapsed{};
    int repeats{1};
    float received_age{-1.f};
    NameGradient name_gradient{};
};

inline void fold_chat_lines(std::vector<ChatHudLine>& lines, int seconds)
{
    if (!seconds) return;
    std::size_t out = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        auto& line = lines[i];
        if (out) {
            auto& previous = lines[out - 1];
            if (!line.warning && !line.notice && !line.collapsed && !previous.collapsed && !line.sender.empty() &&
                line.sender == previous.sender && line.name == previous.name && line.scope == previous.scope &&
                line.text == previous.text && line.reply_name.empty() && previous.reply_name.empty() &&
                line.duel_code.empty() && line.server_code.empty() && previous.duel_code.empty() &&
                previous.server_code.empty() && previous.age - line.age <= seconds) {
                ++previous.repeats;
                previous.age = line.age;
                previous.received_age = line.received_age;
                continue;
            }
        }
        if (out != i) lines[out] = std::move(line);
        ++out;
    }
    lines.resize(out);
}

[[nodiscard]] std::vector<std::string_view> wrap_chat_text(ImFont& font, float size,
                                                           float width, std::string_view text,
                                                           bool trim_wrap_space = true);

inline constexpr std::array ability_icon_slots{'c', 'q', 'e', 'x'};

[[nodiscard]] inline std::string ability_icon_path(std::string_view agent, char slot)
{
    return std::format("ui/hud/abilities/{}_{}.png", agent, slot);
}

struct DeathmatchTopBarLayout {
    std::size_t left_count;
    float center_x, center_gap, unit, y;

    [[nodiscard]] constexpr float card_width() const { return 148.f * unit; }
    [[nodiscard]] constexpr float card_height() const { return 97.02319f * unit; }
    [[nodiscard]] constexpr float card_x(std::size_t index) const
    {
        constexpr float pitch = 148.f + 20.f;
        if (index < left_count)
            return center_x - center_gap - (pitch * float(left_count - index) - 10.f) * unit;
        return center_x + center_gap + (10.f + pitch * float(index - left_count)) * unit;
    }
};

[[nodiscard]] constexpr DeathmatchTopBarLayout deathmatch_top_bar_layout(
    unsigned width, unsigned height, std::size_t count)
{
    const float scale = float(height) / 1080.f;
    const float nominal_unit = 0.8f * (51.436447f / 97.02319f) * scale;
    const auto left_count = count / 2 + count % 2;
    const float center_x = float(width) * .5f;
    const float center_gap = std::min(419.6741f * nominal_unit * .5f, center_x);
    const float fit = (center_x - center_gap) / (168.f * float(std::max(std::size_t{1}, left_count)));
    const float y = (540.f + (18.980528f - 128.37196f - 540.f) * .8f) * scale;
    return {left_count, center_x, center_gap, std::min(nominal_unit, fit), y};
}

struct IngameHudData {
    ScoreboardHud scoreboard;
    std::optional<SpectatorHud> spectator;
    bool active{};
    bool minimap_rotates{false};
    bool minimap_centered{true};
    bool blinded{};
    float minimap_size{1.1f};
    bool minimap_cones{true};
    MinimapSight minimap_reach{};
    float minimap_zoom{1.5f};
    std::string self_agent{"kayo"};
    std::string ability_icon_agent;
    std::string enemy_agent{"kayo"};
    int self_color{-1};
    int enemy_color{-1};
    int enemy_highlight{};
    std::vector<KillFeedRow> killfeed;
    bool free_for_all{};
    std::optional<unsigned> round_reaction_ms;
    float round_reaction_age{};  // seconds since the deciding kill
    bool kill_banner{};          // the kill banner holds the assist banner's spot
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
    std::vector<std::optional<std::array<float, 2>>> practice_path;
    struct PracticeKeys {
        std::string save, find;
        bool can_show_landing{}, showing_landing{}, can_hide{};
    };
    std::optional<PracticeKeys> practice_keys;
    std::optional<std::array<float, 2>> practice_landing_xz;
    float guide_alpha{};
    std::string map_id;
    // From the drawn map. Without it the HUD reads the map pack itself.
    const av::assets::MapMinimap* minimap{};
    float player_x{};
    float player_z{};
    float player_yaw{};
    std::vector<MinimapMarker> markers;
    std::vector<MinimapPulse> pulses;

    enum class ArmorType { none, light, heavy };

    std::optional<int> health;
    std::optional<int> armor;
    float armor_max{};      // shield capacity; 0 when unknown
    int magazine_size{};    // 0 when unknown
    ArmorType armor_type{ArmorType::none};
    int magazine{};
    int reserve{};
    bool is_melee{};

    double timer_seconds{};
    bool show_round_status{true};
    bool hide_round_timer{}, hide_ammo{};
    // Kill Contract and Counter Raze overlays (special drills only).
    std::optional<av::sim::DrillSpecialView> special;
    std::array<float, 2> hold_offset{}; // Hold dot NDC in half-height units.
    float hold_radius{}; // Hold dot radius in half-height units, 0 when hidden.
    std::optional<av::sim::DrillWaves> waves;
    int left_score{};
    int right_score{};
    bool show_scores{};
    bool deathmatch_mode{};
    const char* deathmatch_phase_label{};
    int deathmatch_goal{40};
    struct DeathmatchTopCard {
        std::string agent_id;
        int color{-1};
        int kills{};
        int deaths{};
        int place{1};
        bool self{};
    };
    std::vector<DeathmatchTopCard> deathmatch_cards;
    std::vector<HudPortrait> ally_portraits;
    std::vector<HudPortrait> enemy_portraits;

    av::sim::AgentId agent{av::sim::AgentId::none};
    bool abilities_enabled{};
    std::array<AbilitySlotHud, 4> abilities{{{}, {.key = "Q"}, {.key = "E"}, {.key = "X"}}};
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
    // Bound Use key and what it does here (rope or map switch), empty when nothing is in reach.
    std::string use_key;
    std::string use_action;
    // In-match all chat, oldest first, and the open input line.
    std::vector<ChatHudLine> chat;
    bool chat_open{};
    ChatHudView chat_view;
    std::string chat_input;
    std::size_t chat_caret{};
    bool chat_settings_open{}, keep_chat_visible{};
    std::uint32_t chat_name_rgb{};
    MatchChatScope chat_scope{};
};

// In-game HUD: top-left centred minimap (from content/maps/<id>.pack), top-center
// timer and score wings, and bottom-center health, ability bar and ammo readout.
struct ReplayBar;
class IngameHud {
public:
    IngameHud(ID3D11Device*, const std::filesystem::path& root);
    ~IngameHud();
    IngameHud(const IngameHud&) = delete;
    IngameHud& operator=(const IngameHud&) = delete;

    void set_map(std::string_view map_id, const av::assets::MapMinimap* drawn = nullptr);
    void draw_replay(const ReplayBar&, unsigned width, unsigned height);
    void draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
              unsigned width, unsigned height, const IngameHudData& data)
    {
        draw(context, target, width, height, data, {}, true, data.hud_time_seconds);
    }
    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, unsigned width, unsigned height,
              const IngameHudData&, const MatchTitle&, bool title_visible, double now);
    [[nodiscard]] const ChatHudLayout& chat_layout() const { return chat_render_.layout; }
    [[nodiscard]] const HudWorkStats& last_work_stats() const noexcept { return work_stats_; }
    // True once after a title appears on screen. The render thread draws, the main loop asks.
    [[nodiscard]] bool take_match_title_started() { return match_title_started_.exchange(false); }

private:
    ChatRenderState chat_render_;
    ImFont* chat_history_font_{};
    ChatEmojiGlyphs chat_emoji_glyphs_;
    ChatEmojiGlyphs name_emoji_glyphs_;
    struct Sprite {
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> backing;
        unsigned width{}, height{};
    };
    using SpriteConstants = HudSpriteInstance;
    struct MinimapConstants {
        std::array<float, 4> rect{};      // center x, center y, half w, half h (NDC)
        std::array<float, 4> player_uv{}; // u0, v0, cos(rotation), sin(rotation)
        std::array<float, 4> scale_uv{};  // UV radius, facing x/y, cone radius
        std::array<float, 4> mode{};      // fixed layout, cone origin x/y (local), cones on
        std::array<float, 4> sight{};     // local to world scaling x/z, yaw, half angle
        MinimapSight reach{};
    };
    static_assert(sizeof(MinimapConstants) == (5 * 4 + minimap_sight_samples) * sizeof(float));

    void load_sprites();
    bool load_sprite(const std::filesystem::path& file, Sprite& out, bool killfeed_portrait = false);
    void draw_sprite(ID3D11DeviceContext*, const Sprite&, std::array<float, 4> rect_px,
                     unsigned screen_w, unsigned screen_h, std::array<float, 4> tint,
                     float angle_rad = 0.f, bool flip_x = false, bool sample_center = false);
    void flush_sprites(ID3D11DeviceContext*);
    void draw_minimap(ID3D11DeviceContext*, unsigned width, unsigned height,
                      const IngameHudData&, float scale);
    void draw_killfeed(ImDrawList*, ImFont*, const IngameHudData&, unsigned width, unsigned height,
                       float scale, double now);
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
    // DIN Next at atlas sizes large enough for the bottom readouts.
    ImFont* vitals_big_{};
    ImFont* vitals_small_{};
    ImFont* vitals_reserve_{};
    ImFont* killfeed_numeral_font_{};
    ImFont* title_font_{};
    MatchTitleTimeline match_title_;
    std::atomic_bool match_title_started_{};
    HudLabelCache<std::string> match_title_label_, match_title_detail_;
    ImFont* use_key_font_{};

    Microsoft::WRL::ComPtr<ID3D11VertexShader> sprite_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> sprite_ps_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> minimap_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> minimap_ps_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> sprite_cb_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> instance_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> instance_ps_;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> instance_layout_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> instance_buffer_;
    std::size_t instance_capacity_{};
    HudSpriteBatch<ID3D11ShaderResourceView*> sprite_batch_;
    HudExactUploadCache<MinimapConstants> minimap_upload_;
    HudWorkStats work_stats_;
    HudLabelCache<int> timer_label_, left_score_label_, right_score_label_;
    HudLabelCache<int> health_label_, armor_label_, overheal_label_, magazine_label_;
    std::array<HudLabelCache<std::string>, 4> ability_key_labels_;
    std::vector<const Sprite*> wheel_icons_;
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
    Sprite dm_center_frame_;
    Sprite dm_timer_bracket_;
    Sprite dm_card_background_;
    Sprite dm_card_gradient_;
    Sprite dm_score_progress_;
    Sprite timer_center_;
    Sprite armor_shield_outline_;
    Sprite armor_shield_fill_;
    Sprite healthbar_;
    Sprite armor_icon_;
    // Indexed by HudPortraitKind: 0=jett, 1=neon, 2=chamber, 3=reyna, 4=kayo, 5=bot, 6=iso, 7=raze, 8=hush.
    std::array<Sprite, 9> portraits_;
    // Vulcan/glitched KAY/O portrait per picked color (ui/kayo_colors/kayo_<n>.png).
    std::array<Sprite, 8> kayo_colors_;
    Sprite weapon_ornament_;
    Sprite scoreboard_backer_;
    Sprite killfeed_point_, killfeed_headshot_, killfeed_wallpen_, killfeed_me_border_, killfeed_gradient_;
    Sprite killfeed_plate_;
    Sprite killfeed_fire_, killfeed_smoke_;
    Sprite assist_icon_;
    Sprite title_ornament_;
    Sprite low_state_;
    double low_health_since_{-1.0}, low_ammo_since_{-1.0};  // HUD clock; negative when not low
    std::unordered_map<std::string, Sprite> killfeed_portraits_;
    std::unordered_map<std::string, Sprite> scoreboard_portraits_;
    std::unordered_map<unsigned, Sprite> scoreboard_rank_icons_;
    std::unordered_map<std::string, Sprite> killfeed_weapons_;
    std::unordered_map<std::string, Sprite> weapon_icons_;
    // charge_segs_[count - 1][idx] for count in 1..4.
    std::array<std::array<Sprite, 4>, 4> charge_segs_;
    // Indexed by [agent: 0=jett, 1=neon, 2=chamber, 3=reyna, 4=iso, 5=raze, 6=hush][slot: 0=C, 1=Q, 2=E, 3=X].
    std::unordered_map<std::string, std::array<Sprite, ability_icon_slots.size()>> ability_icons_;

    struct MinimapCallout {
        std::string name;
        float x, z;
        std::array<char, 2> site{};
    };
    struct Minimap {
        std::string id;
        std::vector<MinimapCallout> callouts;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> texture;
        double scale_u{1.0}, offset_u{0.0}, scale_v{1.0}, offset_v{0.0};
    };
    // Keep the current map, its staged replacement, and the waiting range ready.
    std::array<Minimap, 3> minimaps_;
    // The Deathmatch portrait strip reaches the left edge, so its map starts below it.
    float minimap_top(bool portrait_strip) const
    {
        return (portrait_strip ? 56.f : 0.f) + (minimaps_.front().callouts.empty() ? 10.f : 42.f);
    }
};

} // namespace aimval
