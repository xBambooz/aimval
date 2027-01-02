#include "player_settings.hpp"
#include "chat_color.hpp"

#include "av/core/json.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>

#include <cmath>
#include <string>
#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <memory>
#include <system_error>

namespace aimval {
namespace fs = std::filesystem;
using nlohmann::json;
namespace {

constexpr std::array agent_shadow_names{"off", "blob"};

template<class T>
void read(const json& doc, const char* key, T& value)
{
    if (const auto it = doc.find(key); it != doc.end()) {
        try {
            value = it->get<T>();
        } catch (const json::exception&) {
            // Retain the default for a field written with a different type.
        }
    }
}

template<class T>
void read_range(const json& doc, const char* key, T& value, T low, T high)
{
    const auto it = doc.find(key);
    if (it != doc.end() && it->is_number() &&
        (!std::is_integral_v<T> || it->is_number_integer())) {
        const auto number = it->get<double>();
        if (std::isfinite(number) && number >= low && number <= high) {
            value = static_cast<T>(number);
        }
    }
}

std::string chat_text(const json& item, std::size_t limit)
{
    if (!item.is_string()) return {};
    const auto& text = item.get_ref<const std::string&>();
    std::size_t end = 0;
    while (end < text.size() && limit-- > 0) {
        ++end;
        while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) ++end;
    }
    return text.substr(0, end);
}

void read_chat(const json& doc, ChatSettings& chat)
{
    if (!doc.is_object()) return;
    for (const auto& option : chat_options) {
        auto& value = chat.*option.value;
        const auto item = doc.find(option.key);
        if (option.toggle() && item != doc.end() && item->is_boolean()) {
            value = item->get<bool>();
        } else {
            read_range(doc, option.key, value, option.low, option.high);
        }
    }

    const auto read_words = [&](const char* key, auto& words, std::size_t cap) {
        const auto list = doc.find(key);
        if (list == doc.end() || !list->is_array()) return;
        words.clear();
        for (std::size_t i = 0; i < std::min(cap, list->size()); ++i) {
            auto text = chat_text((*list)[i], 60);
            if (!text.empty()) words.push_back(std::move(text));
        }
    };
    read_words("filters", chat.filters, 100);
    read_words("watch", chat.watch, 20);

    if (const auto list = doc.find("blocked"); list != doc.end() && list->is_array()) {
        chat.blocked.clear();
        for (std::size_t i = 0; i < std::min<std::size_t>(500, list->size()); ++i) {
            const auto& item = (*list)[i];
            const auto id = item.find("id");
            const auto name = item.find("name");
            if (id == item.end() || !id->is_string() || name == item.end() || !name->is_string()) continue;
            const auto& sender = id->get_ref<const std::string&>();
            if (!sender.empty() && sender.size() <= 128 && !chat_blocked(chat, sender)) {
                chat.blocked.push_back({sender, chat_text(*name, 24)});
            }
        }
    }
    if (const auto list = doc.find("presets"); list != doc.end() && list->is_array()) {
        for (std::size_t i = 0; i < std::min(chat.presets.size(), list->size()); ++i) {
            const auto& item = (*list)[i];
            if (item.is_string()) chat.presets[i] = chat_text(item, 100);
        }
    }
    if (const auto item = doc.find("client"); item != doc.end()) {
        auto& client = chat.client;
        client.clear();
        if (item->is_string()) {
            const auto& id = item->get_ref<const std::string&>();
            if (id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string::npos) {
                client = id;
            }
        }
    }
}

json write_chat(const ChatSettings& chat)
{
    json blocked = json::array();
    for (const auto& player : chat.blocked) {
        blocked.push_back({{"id", player.id}, {"name", player.name}});
    }
    json doc{
        {"blocked", std::move(blocked)}, {"filters", chat.filters}, {"watch", chat.watch},
        {"presets", chat.presets}, {"client", chat.client}
    };
    for (const auto& option : chat_options) {
        doc[option.key] = chat.*option.value;
    }
    return doc;
}

void read_tracer_look(const json& doc, TracerLook& look)
{
    read(doc, "enabled", look.enabled);
    std::string color;
    read(doc, "color", color);
    if (valid_tracer_color(color)) look.color = color;
    for (const auto& range : tracer_ranges) {
        const auto it = doc.find(range.key);
        if (it != doc.end() && it->is_number() && std::isfinite(it->get<double>())) {
            look.*range.value = std::clamp(it->get<double>(), range.min, range.max);
        }
    }
    read_range(doc, "frequency", look.frequency, 1, 10);
    read(doc, "random", look.random);
}

void read_angle_aids(const json& doc, AngleAidSettings& aids)
{
    read(doc, "killOrder", aids.kill_order);
    read(doc, "aimLine", aids.height_tick);
    // Retired world-space head-height guide: ignore legacy opt-ins.
    aids.wall_lines = false;
    read(doc, "nextBotXray", aids.next_bot_xray);
}

json write_angle_aids(const AngleAidSettings& aids)
{
    return {{"killOrder", aids.kill_order}, {"aimLine", aids.height_tick},
            {"headLines", false}, {"nextBotXray", aids.next_bot_xray}};
}

json write_tracer_look(const TracerLook& look, bool shooter)
{
    json doc{{"enabled", look.enabled}, {"color", look.color}};
    for (const auto& range : tracer_ranges) {
        if (shooter || range.value != &TracerLook::chance) doc[range.key] = look.*range.value;
    }
    if (shooter) {
        doc["frequency"] = look.frequency;
        doc["random"] = look.random;
    }
    return doc;
}

}

int parse_fps_limit(std::string_view text, int current, int minimum)
{
    constexpr std::string_view whitespace = " \t\r\n\f\v";
    const auto first = text.find_first_not_of(whitespace);
    if (first == std::string_view::npos) return current;
    text = text.substr(first, text.find_last_not_of(whitespace) - first + 1);
    int value{};
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ptr != end) return current;
    if (parsed.ec == std::errc::result_out_of_range) return text.front() == '-' ? minimum : 10000;
    return parsed.ec == std::errc{} ? std::clamp(value, minimum, 10000) : current;
}

fs::path player_settings_path()
{
    const auto appdata = _wgetenv(L"APPDATA");
    if (appdata && *appdata) {
        return fs::path(appdata) / "AimVal" / "settings.json";
    }

    PWSTR known = nullptr;
    const auto result = SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &known);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(known, CoTaskMemFree);
    if (FAILED(result) || !folder || !*folder.get()) {
        throw std::runtime_error("APPDATA is unavailable");
    }
    return fs::path(folder.get()) / "AimVal" / "settings.json";
}

PlayerSettings load_player_settings(const fs::path& path, PlayerSettings value)
{
    if (!fs::exists(path)) {
        return value;
    }
    const auto doc = av::read_json(path);
    read(doc, "welcomeSeen", value.welcome_seen);
    read(doc, "welcomeNewsVersion", value.welcome_news_version);
    read_range(doc, "sensitivity", value.sensitivity, .001, 10.);
    read_range(doc, "ads", value.ads, .01, 10.);
    read_range(doc, "scope", value.scope, .01, 10.);
    read_range(doc, "dpi", value.dpi, 1, 100000);
    read_range(doc, "monitor", value.monitor, 1, 64);
    read_range(doc, "cap", value.cap, 0, 10000);
    read_range(doc, "maxFpsBackground", value.max_fps_background, 1, 10000);
    read(doc, "limitFpsBackground", value.limit_fps_background);
    read_range(doc, "reflex", value.reflex, 0, 2);
    read(doc, "frame_warp", value.frame_warp);
    read_range(doc, "anti_aliasing", value.anti_aliasing, 0, 3);
    int filtering = value.anisotropic_filtering;
    read_range(doc, "anisotropic_filtering", filtering, 1, 16);
    if (filtering == 1 || filtering == 2 || filtering == 4 || filtering == 8 || filtering == 16) {
        value.anisotropic_filtering = filtering;
    }
    read_range(doc, "rank", value.rank, 0, 8);
    read(doc, "duelMap", value.duel_map);
    read(doc, "duelWeapon", value.duel_weapon);
    read_range(doc, "duelBotRank", value.duel_bot_rank, 0, 13);
    read_range(doc, "duelFriendServer", value.duel_friend_server, 0, 1);
    read_range(doc, "duelBotServer", value.duel_bot_server, 0, 1);
    read_range(doc, "duelColor", value.duel_color, 0, 7);
    std::string duel_agent;
    read(doc, "duelAgent", duel_agent);
    if (!duel_agent.empty() && duel_agent.size() <= 32) value.duel_agent = std::move(duel_agent);
    std::string duel_name;
    read(doc, "duelName", duel_name);
    if (!duel_name.empty() && duel_name.size() <= 96) value.duel_name = std::move(duel_name);
    read(doc, "movementRuleset", value.movement_ruleset);
    if (!valid_movement_ruleset(value.movement_ruleset)) {
        value.movement_ruleset = "valorant";
    }
    read(doc, "kayoTint", value.kayo_tint);
    read_range(doc, "enemy_highlight", value.enemy_highlight, 0, 3);
    read_range(doc, "volume", value.volume, 0.f, 1.f);
    read(doc, "streakAnnouncements", value.streak_announcements);
    read(doc, "matchTitleSound", value.match_title_sound);
    read_range(doc, "announcerVolume", value.announcer_volume, 0.f, 1.f);
    read_range(doc, "ambienceVolume", value.ambience_volume, 0.f, 1.f);
    // "hrtf" (retired, spatial audio is always on) is ignored and not saved again.
    read(doc, "borderless", value.borderless);
    read(doc, "fullscreen", value.fullscreen);
    value.fullscreen = value.fullscreen && value.borderless;
    read(doc, "show_network_rtt", value.show_network_rtt);
    read(doc, "discordPresence", value.discord_presence);
    read(doc, "shareRankedReplays", value.share_ranked_replays);
    read(doc, "preaimAnalysis", value.preaim_analysis);
    read(doc, "show_packet_loss", value.show_packet_loss);
    std::string graph_mode;
    read(doc, "shootingErrorGraph", graph_mode);
    const auto graph = std::ranges::find(shot_graph_mode_names, graph_mode);
    if (graph != shot_graph_mode_names.end()) {
        value.shot_graph = static_cast<ShotGraphMode>(graph - shot_graph_mode_names.begin());
    }
    std::string movement_mode;
    read(doc, "movementHud", movement_mode);
    const auto movement = std::ranges::find(movement_hud_mode_names, movement_mode);
    value.movement_hud = movement == movement_hud_mode_names.end() ? MovementHudMode::off
        : static_cast<MovementHudMode>(movement - movement_hud_mode_names.begin());
    if (const auto aids = doc.find("angleAids"); aids != doc.end()) {
        if (const auto easy = aids->find("easy"); easy != aids->end())
            read_angle_aids(*easy, value.easy_angle_aids);
        if (const auto other = aids->find("other"); other != aids->end())
            read_angle_aids(*other, value.angle_aids);
    }
    read_range(doc, "network_buffering", value.network_buffering, 0, 2);
    read(doc, "ads_toggle", value.ads_toggle);
    bool sniper_ads_toggle = value.ads_toggle;
    read(doc, "sniper_ads_toggle", sniper_ads_toggle);
    value.sniper_ads_toggle = sniper_ads_toggle;
    read(doc, "scope_zoom_key_only", value.scope_zoom_key_only);
    read(doc, "auto_rescope_sniper", value.auto_rescope_sniper);
    read(doc, "crouch_toggle", value.crouch_toggle);
    read(doc, "skip_death_cam", value.skip_death_cam);
    read_range(doc, "scroll_jump", value.scroll_jump, 0, 3);
    bool scroll_cycle_migrated = false;
    read(doc, "scroll_cycle_default_on", scroll_cycle_migrated);
    if (scroll_cycle_migrated) read(doc, "scroll_cycle", value.scroll_cycle);
    else if (doc.contains("scroll_cycle")) value.scroll_cycle = true;
    read(doc, "auto_equip_strongest", value.auto_equip_strongest);
    read(doc, "auto_equip_skip_melee", value.auto_equip_skip_melee);
    read(doc, "left_handed", value.left_handed);
    read(doc, "vsync", value.vsync);
    read(doc, "invert_mouse_y", value.invert_mouse_y);
    // "raw_input_buffer" (retired, buffered reading is always on) is ignored and not saved again.
    read(doc, "default_to_walk", value.default_to_walk);
    read(doc, "killBanner", value.killBanner);
    read_range(doc, "chatNameRgb", value.chat_name_rgb, 0u, 0xFFFFFFu);
    if (!readable_chat_color(value.chat_name_rgb)) value.chat_name_rgb = 0;
    read(doc, "keepMatchChatVisible", value.keep_match_chat_visible);
    if (const auto chat = doc.find("chat"); chat != doc.end()) read_chat(*chat, value.chat);
    read(doc, "minimapRotates", value.minimap_rotates);
    if (doc.contains("minimapZoomValorant")) {
        read_range(doc, "minimapZoomValorant", value.minimap_zoom, .5f, 2.f);
    } else if (doc.contains("minimapZoom")) {
        float legacy = 0;
        read_range(doc, "minimapZoom", legacy, .75f, 5.f);
        if (legacy > 0) value.minimap_zoom = std::clamp(legacy * .6f, .5f, 2.f);
    }
    read(doc, "minimapCentered", value.minimap_centered);
    read_range(doc, "minimapSize", value.minimap_size, .8f, 1.2f);
    read(doc, "minimapVisionCones", value.minimap_vision_cones);
    read(doc, "minimapDrillEnemies", value.minimap_drill_enemies);
    if (const auto it = doc.find("bulletTracers"); it != doc.end() && it->is_object()) {
        read(*it, "enabled", value.tracers.enabled);
        std::string mode;
        read(*it, "mode", mode);
        value.tracers.custom = mode == "custom";
        if (const auto player = it->find("player"); player != it->end())
            read_tracer_look(*player, value.tracers.player);
        if (const auto enemy = it->find("enemy"); enemy != it->end())
            read_tracer_look(*enemy, value.tracers.enemy);
        if (const auto skins = it->find("skins"); skins != it->end()) {
            for (std::size_t i = 0; i < value.tracers.skins.size(); ++i) {
                if (const auto skin = skins->find(tracer_skins[i].id); skin != skins->end())
                    read_tracer_look(*skin, value.tracers.skins[i]);
            }
        }
    }
    if (const auto it = doc.find("headshotEffect"); it != doc.end() && it->is_string()) {
        value.headshot_effect = parse_headshot_effect(it->get_ref<const std::string&>());
    }
    read(doc, "valorant_lighting", value.valorant_lighting);
    // port: app/video-settings.js:101-105 @91eb5be; retain old Skybox choices once.
    if (const auto it = doc.find(sky_background_key); it != doc.end()) {
        if (it->is_string()) value.skybox = it->get_ref<const std::string&>() != "original";
    } else {
        read(doc, "skybox", value.skybox);
    }
    if (const auto viewmodel = doc.find("viewmodel");
        viewmodel != doc.end() && viewmodel->is_object()) {
        read(*viewmodel, "kayo_arms", value.kayo_arms);
    }
    if (const auto video = doc.find("video"); video != doc.end() && video->is_object()) {
        read(*video, "shadow_cascades", value.shadow_cascades);
        read(*video, "ssao", value.ssao);
        read(*video, "map_vfx", value.map_vfx);
        read_range(*video, "map_vfx_density", value.map_vfx_density, 0.0f, 1.0f);
        std::string mode;
        read(*video, "agent_shadows", mode);
        if (mode == "capsules") {
            value.agent_shadows = 1;
        } else {
            const auto choice = std::ranges::find(agent_shadow_names, mode);
            if (choice != agent_shadow_names.end()) {
                value.agent_shadows = static_cast<int>(choice - agent_shadow_names.begin());
            }
        }
        value.agent_shadows = std::clamp(value.agent_shadows, 0, 1);
        std::string lamps;
        read(*video, "map_lamps", lamps);
        if (lamps == "few") {
            value.few_map_lamps = true;
        } else if (lamps == "all") {
            value.few_map_lamps = false;
        }
        std::string textures;
        read(*video, "map_textures", textures);
        if (textures == "flat") {
            value.flat_map_textures = true;
        } else if (textures == "normal") {
            value.flat_map_textures = false;
        }
        read(*video, "map_culling", value.map_culling);
        read(*video, "profile_passes", value.profile_passes);
        read(*video, "bot_ragdoll", value.bot_ragdoll);
        read(*video, "sun_shadows", value.sun_shadows);
        std::string ui_mode;
        read(*video, "interface_mode", ui_mode);
        if (ui_mode == "performance" || ui_mode == "enhanced") {
            value.interface_mode = parse_interface_mode(ui_mode);
        }
        std::string preset;
        read(*video, "graphics_preset", preset);
        if (const auto parsed = parse_graphics_preset(preset)) {
            value.graphics_preset = *parsed;
        }
        if (const auto prev = video->find("compat_prev"); prev != video->end() && prev->is_object()) {
            CompatPrevious cp;
            read(*prev, "map_culling", cp.map_culling);
            std::string prev_ui;
            read(*prev, "interface_mode", prev_ui);
            if (prev_ui == "performance" || prev_ui == "enhanced") {
                cp.interface_mode = parse_interface_mode(prev_ui);
            }
            read_range(*prev, "anti_aliasing", cp.anti_aliasing, 0, 3);
            read(*prev, "few_map_lamps", cp.few_map_lamps);
            value.compat_prev = cp;
        }
        double render_scale = value.render_scale;
        read_range(*video, "render_scale", render_scale, .25, 2.);
        value.render_scale = valid_render_scale(render_scale) ? render_scale : render_scale_default;
        std::string aspect_method, screen_scaling, resolution;
        read(*video, "aspect_method", aspect_method);
        if (aspect_method == "fill" || aspect_method == "letterbox" || aspect_method == "valorant") {
            value.aspect_method = aspect_method;
        }
        read(*video, "screen_scaling", screen_scaling);
        if (screen_scaling == "stretch" || screen_scaling == "fit") {
            value.screen_scaling = screen_scaling;
        }
        read(*video, "resolution", resolution);
        value.resolution_width = value.resolution_height = 0;
        // openVaim vA: WxH, 640 to 7680 by 480 to 4320, aspect 1 to 4; anything else is native.
        unsigned w{}, h{};
        const auto end = resolution.data() + resolution.size();
        const auto width = std::from_chars(resolution.data(), end, w);
        if (width.ec == std::errc{} && width.ptr != end && *width.ptr == 'x') {
            const auto height = std::from_chars(width.ptr + 1, end, h);
            if (height.ec == std::errc{} && height.ptr == end &&
                w >= 640 && w <= 7680 && h >= 480 && h <= 4320 && w >= h && w <= h * 4) {
                value.resolution_width = w;
                value.resolution_height = h;
            }
        }
        std::string counter;
        read(*video, "performance_counter", counter);
        if (const auto choice = std::ranges::find(performance_counter_names, counter);
            choice != performance_counter_names.end()) {
            value.performance_counter = static_cast<int>(choice - performance_counter_names.begin());
        }
        value.performance_counter = std::clamp(value.performance_counter, 0, 2);
    }
    // An old Potato save becomes the separate choices once, as upstream
    // video-settings.js:40-43 migrates aim-potato-v1.
    bool potato = false;
    read(doc, "potato", potato);
    if (!potato) {
        read(doc, "potatoMode", potato);
    }
    if (!potato) {
        if (const auto video = doc.find("video"); video != doc.end() && video->is_object()) {
            read(*video, "potato", potato);
        }
    }
    if (potato) {
        const auto split = video_split_from_potato(video_split_settings(value));
        value.few_map_lamps = split.few_map_lamps;
        value.map_culling = split.map_culling;
        value.sun_shadows = split.sun_shadows;
        value.anti_aliasing = 0;
        value.interface_mode = InterfaceMode::performance;
    }
    read(doc, "favorites", value.favorites);
    if (const auto it = doc.find("crosshair"); it != doc.end() && it->is_object()) {
        value.crosshair = *it;
    }
    if (const auto it = doc.find("drillLoadouts"); it != doc.end() && it->is_object()) {
        value.drill_loadouts = *it;
    }
    if (const auto it = doc.find("binds"); it != doc.end() && it->is_object()) {
        for (auto& [action, keys] : value.binds.items()) {
            const auto entry = it->find(action);
            if (action != "exit" && entry != it->end() && entry->is_array() &&
                entry->size() <= 2 && std::ranges::all_of(*entry, [](const json& key) {
                    return key.is_number_integer() && key >= 0 && key <= 258;
                })) {
                // Older profiles stored the default F2 scene flag alongside every bind.
                if (action == "flagSeen" && !it->contains("serverAgentPicker") && *entry == json::array({113}))
                    continue;
                keys = *entry;
            }
        }
    }
    // These effects are always on; legacy saves that turned them off are overridden.
    value.killBanner = true;
    value.kayo_arms = true;
    value.tracers.enabled = true;
    return value;
}

void save_player_settings(const fs::path& path, const PlayerSettings& value)
{
    const auto shadow_mode = static_cast<unsigned>(value.agent_shadows);
    json tracer_skins_json = json::object();
    for (std::size_t i = 0; i < value.tracers.skins.size(); ++i)
        tracer_skins_json[tracer_skins[i].id] = write_tracer_look(value.tracers.skins[i], false);
    json video_json{
        {"shadow_cascades", value.shadow_cascades},
        {"ssao", value.ssao},
        {"map_vfx", value.map_vfx},
        {"map_vfx_density", value.map_vfx_density},
        {"map_lamps", value.few_map_lamps ? "few" : "all"},
        {"map_textures", value.flat_map_textures ? "flat" : "normal"},
        {"map_culling", value.map_culling},
        {"profile_passes", value.profile_passes},
        {"bot_ragdoll", value.bot_ragdoll},
        {"sun_shadows", value.sun_shadows},
        {"render_scale", value.render_scale},
        {"aspect_method", value.aspect_method},
        {"screen_scaling", value.screen_scaling},
        {"resolution", value.resolution_width && value.resolution_height
            ? std::to_string(value.resolution_width) + "x" + std::to_string(value.resolution_height)
            : std::string("native")},
        {"performance_counter", performance_counter_names[
            static_cast<std::size_t>(std::clamp(value.performance_counter, 0, 2))]},
        {"interface_mode", interface_mode_name(value.interface_mode)},
        {"graphics_preset", graphics_preset_name(effective_graphics_preset(value))},
        {"agent_shadows", shadow_mode < agent_shadow_names.size()
            ? agent_shadow_names[shadow_mode] : agent_shadow_names.back()}
    };
    if (value.compat_prev) {
        video_json["compat_prev"] = {
            {"map_culling", value.compat_prev->map_culling},
            {"interface_mode", interface_mode_name(value.compat_prev->interface_mode)},
            {"anti_aliasing", value.compat_prev->anti_aliasing},
            {"few_map_lamps", value.compat_prev->few_map_lamps},
        };
    }
    const json doc{
        {"sensitivity", value.sensitivity}, {"ads", value.ads}, {"scope", value.scope},
        {"dpi", value.dpi}, {"monitor", value.monitor}, {"cap", value.cap},
        {"limitFpsBackground", value.limit_fps_background},
        {"maxFpsBackground", value.max_fps_background},
        {"reflex", value.reflex}, {"frame_warp", value.frame_warp}, {"borderless", value.borderless},
        {"fullscreen", value.fullscreen},
        {"show_network_rtt", value.show_network_rtt}, {"show_packet_loss", value.show_packet_loss},
        {"discordPresence", value.discord_presence},
        {"shareRankedReplays", value.share_ranked_replays},
        {"preaimAnalysis", value.preaim_analysis},
        {"shootingErrorGraph", shot_graph_mode_names[static_cast<std::size_t>(value.shot_graph)]},
        {"movementHud", movement_hud_mode_names[static_cast<std::size_t>(value.movement_hud)]},
        {"angleAids", {{"easy", write_angle_aids(value.easy_angle_aids)},
                       {"other", write_angle_aids(value.angle_aids)}}},
        {"network_buffering", value.network_buffering},
        {"anti_aliasing", value.anti_aliasing},
        {"anisotropic_filtering", value.anisotropic_filtering},
        {"valorant_lighting", value.valorant_lighting},
        {std::string(sky_background_key), value.skybox ? "autumn" : "original"},
        {"viewmodel", {{"kayo_arms", value.kayo_arms}}},
        {"video", std::move(video_json)},
        {"ads_toggle", value.ads_toggle},
        {"sniper_ads_toggle", value.sniper_ads_toggle.value_or(value.ads_toggle)},
        {"scope_zoom_key_only", value.scope_zoom_key_only},
        {"auto_rescope_sniper", value.auto_rescope_sniper},
        {"crouch_toggle", value.crouch_toggle},
        {"skip_death_cam", value.skip_death_cam},
        {"scroll_jump", value.scroll_jump}, {"scroll_cycle", value.scroll_cycle},
        {"scroll_cycle_default_on", true},
        {"auto_equip_strongest", value.auto_equip_strongest},
        {"auto_equip_skip_melee", value.auto_equip_skip_melee},
        {"left_handed", value.left_handed},
        {"vsync", value.vsync}, {"invert_mouse_y", value.invert_mouse_y},
        {"default_to_walk", value.default_to_walk},
        {"killBanner", value.killBanner},
        {"chatNameRgb", value.chat_name_rgb},
        {"keepMatchChatVisible", value.keep_match_chat_visible},
        {"chat", write_chat(value.chat)},
        {"minimapRotates", value.minimap_rotates},
        {"minimapZoomValorant", value.minimap_zoom},
        {"minimapCentered", value.minimap_centered},
        {"minimapSize", value.minimap_size},
        {"minimapVisionCones", value.minimap_vision_cones},
        {"minimapDrillEnemies", value.minimap_drill_enemies},
        {"bulletTracers", {{"enabled", value.tracers.enabled},
                           {"mode", value.tracers.custom ? "custom" : "original"},
                           {"player", write_tracer_look(value.tracers.player, true)},
                           {"enemy", write_tracer_look(value.tracers.enemy, true)},
                           {"skins", std::move(tracer_skins_json)}}},
        {"headshotEffect", headshot_effect_name(value.headshot_effect)},
        {"volume", value.volume}, {"rank", value.rank},
        {"announcerVolume", value.announcer_volume},
        {"streakAnnouncements", value.streak_announcements},
        {"matchTitleSound", value.match_title_sound},
        {"ambienceVolume", value.ambience_volume},
        {"duelMap", value.duel_map}, {"duelWeapon", value.duel_weapon},
        {"duelBotRank", value.duel_bot_rank},
        {"duelFriendServer", value.duel_friend_server}, {"duelBotServer", value.duel_bot_server},
        {"duelColor", value.duel_color}, {"duelAgent", value.duel_agent}, {"duelName", value.duel_name},
        {"movementRuleset", value.movement_ruleset},
        {"kayoTint", value.kayo_tint},
        {"enemy_highlight", value.enemy_highlight},
        {"welcomeSeen", value.welcome_seen}, {"welcomeNewsVersion", value.welcome_news_version},
        {"favorites", value.favorites}, {"crosshair", value.crosshair}, {"binds", value.binds},
        {"drillLoadouts", value.drill_loadouts},
    };
    save_player_json(path, doc);
}

void save_player_json(const fs::path& path, const json& doc)
{
    fs::create_directories(path.parent_path());
    auto temp = path;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    try {
        std::ofstream stream(temp, std::ios::binary);
        stream << doc.dump(2) << '\n';
        stream.close();
        if (!stream) {
            throw std::runtime_error("Cannot write " + path.filename().string());
        }
        // Virus scanners and indexers can briefly hold the old file open.
        for (int retry = 0; !MoveFileExW(temp.c_str(), path.c_str(),
                                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
             ++retry) {
            const auto error = GetLastError();
            if (retry == 15 || (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION)) {
                throw std::system_error(error, std::system_category(),
                                        "Cannot replace " + path.filename().string());
            }
            Sleep(20);
        }
    } catch (...) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw;
    }
}

}
