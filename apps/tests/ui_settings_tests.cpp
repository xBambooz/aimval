#include "match_overlay.hpp"
#include "buy_menu_input.hpp"

#include "player_settings.hpp"
#include "crouch_toggle.hpp"
#include "scroll_input.hpp"
#include "valorant_import.hpp"
#include "valorant_preview.hpp"
#include "map_session.hpp"
#include "av/core/json.hpp"
#include "av/platform/window.hpp"

#include <doctest/doctest.h>
#include <fstream>
#include <memory>

namespace fs = std::filesystem;
using namespace aimval;

TEST_CASE("Agent picker uses configured bindings")
{
    const auto pressed = [](unsigned key) { return key == 'N'; };
    CHECK(agent_picker_down(nlohmann::json::object(), pressed));
    CHECK(agent_picker_down(nlohmann::json{{"agentPicker", {'N'}}}, pressed));
    CHECK_FALSE(agent_picker_down(nlohmann::json{{"agentPicker", {0}}}, pressed));
    const nlohmann::json rebound{{"agentPicker", {'B', 'P'}}};
    CHECK_FALSE(agent_picker_down(rebound, pressed));
    CHECK(agent_picker_down(rebound, [](unsigned key) { return key == 'P'; }));
}

TEST_CASE("Minimap settings default persist and reject invalid zoom")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "minimap/settings.json";
    fs::create_directories(path.parent_path());
    std::ofstream(path) << "{}";
    auto settings = load_player_settings(path, {});
    CHECK_FALSE(settings.minimap_rotates);
    CHECK(settings.minimap_zoom == doctest::Approx(.9));
    std::ofstream(path) << R"({"minimapZoom":2})";
    CHECK(load_player_settings(path, {}).minimap_zoom == doctest::Approx(1.2));
    settings.minimap_rotates = true;
    settings.minimap_zoom = 1.25f;
    save_player_settings(path, settings);
    const auto saved = load_player_settings(path, {});
    CHECK(saved.minimap_rotates);
    CHECK(saved.minimap_zoom == doctest::Approx(1.25));
    std::ofstream(path) << R"({"minimapZoom":99})";
    CHECK(load_player_settings(path, {}).minimap_zoom == doctest::Approx(.9));
}

TEST_CASE("Minimap import reads two lines and defaults the rest")
{
    const auto root = fs::path(AV_TEST_SCRATCH) / "minimap-import";
    fs::create_directories(root);
    const auto ini = root / "RiotUserSettings.ini";
    std::ofstream(ini, std::ios::binary)
        << "[Settings]\n"
           "EAresBoolSettingName::MinimapTranslates=False\n"
           "EAresFloatSettingName::MinimapSize=1.20000005\n"
           "EAresIntSettingName::ColorBlindMode=2\n";
    const auto next = read_valorant({ini}).apply(PlayerSettings{}, 0);
    CHECK_FALSE(next.minimap_centered);
    CHECK(next.minimap_size == doctest::Approx(1.2));
    CHECK(next.minimap_rotates);
    CHECK(next.minimap_zoom == doctest::Approx(.9));
    CHECK(next.minimap_vision_cones);
    CHECK(next.enemy_highlight == 2);

    std::ofstream(ini, std::ios::binary)
        << "[Settings]\n"
           "EAresBoolSettingName::MinimapRotates=False\n"
           "EAresBoolSettingName::MinimapTranslates=True\n"
           "EAresFloatSettingName::MinimapSize=0.8\n"
           "EAresFloatSettingName::MinimapZoom=0.6\n"
           "EAresBoolSettingName::EnableMinimapVisionCones=False\n";
    const auto all = read_valorant({ini}).apply(PlayerSettings{}, 0);
    CHECK_FALSE(all.minimap_rotates);
    CHECK(all.minimap_centered);
    CHECK(all.minimap_size == doctest::Approx(.8));
    CHECK(all.minimap_zoom == doctest::Approx(.6));
    CHECK_FALSE(all.minimap_vision_cones);

    const auto path = root / "settings.json";
    save_player_settings(path, all);
    const auto saved = load_player_settings(path, {});
    CHECK(saved.minimap_centered);
    CHECK(saved.minimap_size == doctest::Approx(.8));
    CHECK_FALSE(saved.minimap_vision_cones);
}

TEST_CASE("Sky background migrates once and persists upstream choices")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "sky-background/settings.json";
    fs::create_directories(path.parent_path());
    std::ofstream(path) << "{}";
    CHECK(load_player_settings(path, {}).skybox);
    for (bool old : {false, true}) {
        std::ofstream(path) << (old ? R"({"skybox":true})" : R"({"skybox":false})");
        auto settings = load_player_settings(path, {});
        CHECK(settings.skybox == old);
        save_player_settings(path, settings);
        const auto doc = av::read_json(path);
        CHECK_FALSE(doc.contains("skybox"));
        CHECK(doc.at("aim-sky-background-v1") == (old ? "autumn" : "original"));
        CHECK(load_player_settings(path, {}).skybox == old);
    }
    std::ofstream(path) << R"({"skybox":false,"aim-sky-background-v1":"autumn"})";
    CHECK(load_player_settings(path, {}).skybox);
    std::ofstream(path) << R"({"skybox":true,"aim-sky-background-v1":"original"})";
    CHECK_FALSE(load_player_settings(path, {}).skybox);
}

TEST_CASE("Headshot effect setting defaults parses and persists")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "headshot-effect/settings.json";
    PlayerSettings settings;
    CHECK(settings.headshot_effect == HeadshotEffect::flash);
    CHECK(parse_headshot_effect("blood") == HeadshotEffect::blood);
    CHECK(parse_headshot_effect("sparks") == HeadshotEffect::sparks);
    CHECK(parse_headshot_effect("Blood") == HeadshotEffect::flash);
    CHECK(parse_headshot_effect("") == HeadshotEffect::flash);
    settings.headshot_effect = HeadshotEffect::blood;
    save_player_settings(path, settings);
    CHECK(load_player_settings(path, {}).headshot_effect == HeadshotEffect::blood);
    settings.headshot_effect = HeadshotEffect::sparks;
    save_player_settings(path, settings);
    CHECK(load_player_settings(path, {}).headshot_effect == HeadshotEffect::sparks);
    settings.headshot_effect = HeadshotEffect::flash;
    save_player_settings(path, settings);
    CHECK(load_player_settings(path, {}).headshot_effect == HeadshotEffect::flash);
}

TEST_CASE("Player settings persist independently of application defaults")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "menu-settings/settings.json";
    PlayerSettings settings;
    CHECK(settings.ads_toggle);
    CHECK_FALSE(settings.scope_zoom_key_only);
    CHECK_FALSE(scope_zoom_key_bound(settings));
    CHECK_FALSE(settings.crouch_toggle);
    CHECK(settings.scroll_jump == 0);
    CHECK_FALSE(settings.scroll_cycle);
    CHECK_FALSE(settings.auto_equip_strongest);
    CHECK_FALSE(settings.auto_equip_skip_melee);
    settings.sensitivity = .32;
    settings.ads = .9;
    settings.scope = 1.2;
    settings.dpi = 1600;
    settings.monitor = 2;
    settings.cap = 480;
    settings.reflex = 2;
    settings.anti_aliasing = 3;
    settings.anisotropic_filtering = 16;
    settings.borderless = false;
    settings.threaded = false;
    settings.ads_toggle = false;
    settings.scope_zoom_key_only = true;
    settings.crouch_toggle = true;
    settings.scroll_jump = 3;
    settings.scroll_cycle = true;
    settings.auto_equip_strongest = true;
    settings.auto_equip_skip_melee = true;
    settings.volume = 0;
    settings.announcer_volume = .35f;
    settings.ambience_volume = .4f;
    settings.rank = 8;
    settings.duel_map = "random";
    settings.duel_weapon = "random-Mid";
    settings.duel_bot_rank = 6;
    settings.duel_friend_server = 1;
    settings.duel_bot_server = 1;
    settings.duel_color = 5;
    settings.duel_name = "Ace Player";
    settings.movement_ruleset = "upstream";
    settings.enemy_highlight = 2;
    settings.favorites = {"drill-one"};
    settings.crosshair["centerDot"] = true;
    settings.binds = {{"jump", {70, 0}}, {"adsZoom2", {0, 86}}};
    save_player_settings(path, settings);
    PlayerSettings defaults;
    defaults.binds = {{"jump", {32}}, {"adsZoom2", {0, 0}}, {"exit", {27}}};
    const auto loaded = load_player_settings(path, defaults);
    CHECK(loaded.sensitivity == .32);
    CHECK(loaded.ads == .9);
    CHECK(loaded.scope == 1.2);
    CHECK(loaded.dpi == 1600);
    CHECK(loaded.monitor == 2);
    CHECK(loaded.cap == 480);
    CHECK(loaded.reflex == 2);
    CHECK(loaded.anti_aliasing == 3);
    CHECK(loaded.anisotropic_filtering == 16);
    CHECK_FALSE(loaded.borderless);
    CHECK_FALSE(loaded.threaded);
    CHECK_FALSE(loaded.ads_toggle);
    CHECK(loaded.scope_zoom_key_only);
    CHECK(scope_zoom_key_bound(loaded));
    CHECK(loaded.crouch_toggle);
    CHECK(loaded.scroll_jump == 3);
    CHECK(loaded.scroll_cycle);
    CHECK(loaded.auto_equip_strongest);
    CHECK(loaded.auto_equip_skip_melee);
    CHECK(loaded.volume == 0);
    CHECK(loaded.announcer_volume == doctest::Approx(.35f));
    CHECK(loaded.ambience_volume == doctest::Approx(.4f));
    CHECK(loaded.rank == 8);
    CHECK(loaded.duel_map == "random");
    CHECK(loaded.duel_weapon == "random-Mid");
    CHECK(loaded.duel_bot_rank == 6);
    CHECK(loaded.duel_friend_server == 1);
    CHECK(loaded.duel_bot_server == 1);
    CHECK(loaded.duel_color == 5);
    CHECK(loaded.duel_name == "Ace Player");
    CHECK(loaded.movement_ruleset == "upstream");
    CHECK(loaded.enemy_highlight == 2);
    CHECK(loaded.favorites == settings.favorites);
    CHECK(loaded.crosshair == settings.crosshair);
    CHECK(loaded.binds.at("jump") == settings.binds.at("jump"));
    CHECK(loaded.binds.at("exit") == defaults.binds.at("exit"));
    std::ofstream(path) << R"({"sensitivity":"bad","cap":-1,"enemy_highlight":5,"duelColor":9,"duelName":"","movementRuleset":"bogus","binds":{"jump":[-1]}})";
    const auto damaged = load_player_settings(path, defaults);
    CHECK(damaged.sensitivity == defaults.sensitivity);
    CHECK(damaged.cap == defaults.cap);
    CHECK(damaged.duel_map == defaults.duel_map);
    CHECK(damaged.duel_weapon == defaults.duel_weapon);
    CHECK(damaged.duel_bot_rank == defaults.duel_bot_rank);
    CHECK(damaged.duel_color == defaults.duel_color);
    CHECK(damaged.duel_name == defaults.duel_name);
    CHECK(damaged.movement_ruleset == defaults.movement_ruleset);
    CHECK(damaged.enemy_highlight == defaults.enemy_highlight);
    CHECK(damaged.binds == defaults.binds);
}

TEST_CASE("Retired hrtf setting still loads old files and is dropped on save")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "menu-settings/legacy-hrtf.json";
    fs::create_directories(path.parent_path());
    PlayerSettings defaults;
    defaults.binds = {{"jump", {32}}};
    for (const bool enabled : {false, true}) {
        std::ofstream(path)
            << R"({"sensitivity":0.5,"volume":0.75,"hrtf":)" << (enabled ? "true" : "false")
            << R"(,"binds":{"jump":[70]}})";
        const auto loaded = load_player_settings(path, defaults);
        CHECK(loaded.sensitivity == doctest::Approx(.5));
        CHECK(loaded.volume == doctest::Approx(.75));
        REQUIRE(loaded.binds.contains("jump"));
        REQUIRE(loaded.binds.at("jump").is_array());
        CHECK(loaded.binds.at("jump").at(0) == 70);
        save_player_settings(path, loaded);
        std::ifstream saved(path);
        const std::string text((std::istreambuf_iterator<char>(saved)),
                               std::istreambuf_iterator<char>());
        CHECK(text.find("\"hrtf\"") == std::string::npos);
        CHECK(text.find("\"sensitivity\"") != std::string::npos);
        CHECK(text.find("\"jump\"") != std::string::npos);
    }
}

TEST_CASE("Scroll jump modes and weapon cycling split the wheel directions")
{
    // Off never jumps; Up and Down use one direction; Both uses either.
    CHECK_FALSE(scroll_action(1, 0, false).jump);
    CHECK(scroll_action(1, 1, false).jump);
    CHECK_FALSE(scroll_action(-1, 1, false).jump);
    CHECK(scroll_action(-2, 2, false).jump);
    CHECK_FALSE(scroll_action(1, 2, false).jump);
    CHECK(scroll_action(1, 3, false).jump);
    CHECK(scroll_action(-1, 3, false).jump);
    CHECK_FALSE(scroll_action(0, 3, true).jump);
    // A notch presses the code the keybind editor stores for its direction.
    CHECK(wheel_key(1) == 255);
    CHECK(wheel_key(-1) == 256);
    CHECK(wheel_key(0) == 0);
    // Cycling is off by default and never takes a direction already used for jumping.
    CHECK(scroll_action(-1, 0, false).cycle == 0);
    CHECK(scroll_action(-1, 0, true).cycle == 1);
    CHECK(scroll_action(1, 0, true).cycle == -1);
    CHECK(scroll_action(1, 1, true).cycle == 0);
    CHECK(scroll_action(-1, 1, true).cycle == 1);
    CHECK(scroll_action(-1, 3, true).cycle == 0);
    // Slots wrap and skip empty ones.
    const auto all = [](int) { return true; };
    const auto no_secondary = [](int slot) { return slot != 1; };
    CHECK(cycle_slot(0, 1, 3, all) == 1);
    CHECK(cycle_slot(2, 1, 3, all) == 0);
    CHECK(cycle_slot(0, -1, 3, all) == 2);
    CHECK(cycle_slot(0, 1, 3, no_secondary) == 2);
    CHECK(cycle_slot(2, -1, 3, no_secondary) == 0);
    CHECK(cycle_slot(2, 1, 3, [](int slot) { return slot == 2; }) == 2);
}

TEST_CASE("Crouch toggle edge rule flips on press and returns raw key when off")
{
    bool last{}, toggled{};
    // Press/release/press: first press flips to true, release keeps true, second press flips to false.
    CHECK(crouch_toggle_step(true, true, last, toggled));   // rising edge, toggled=true
    CHECK(toggled);
    CHECK(crouch_toggle_step(true, false, last, toggled));  // no edge, returns toggled=true
    CHECK(toggled);
    CHECK_FALSE(crouch_toggle_step(true, true, last, toggled)); // rising edge, toggled=false
    CHECK_FALSE(toggled);
    // Holding the key does not flip again.
    CHECK_FALSE(crouch_toggle_step(true, true, last, toggled)); // no edge, returns toggled=false
    CHECK_FALSE(toggled);
    // Turning the setting off returns the raw held key and clears the state.
    CHECK_FALSE(crouch_toggle_step(false, false, last, toggled));
    CHECK_FALSE(toggled);
    CHECK(crouch_toggle_step(false, true, last, toggled));
    CHECK_FALSE(toggled);
    CHECK(crouch_toggle_step(false, true, last, toggled));
}

TEST_CASE("CLI movement ruleset override stays out of saved settings")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "movement-override/settings.json";
    PlayerSettings saved;
    saved.movement_ruleset = "upstream";
    save_player_settings(path, saved);
    const auto loaded = load_player_settings(path, {});

    // The launch flag changes this session only.
    CHECK(movement_ruleset_for_session(loaded, "valorant") == "valorant");
    CHECK(movement_ruleset_for_session(loaded, std::nullopt) == "upstream");
    CHECK(movement_ruleset_for_session(loaded, "bogus") == "upstream");

    // Menus saves its own settings, which the override never changes.
    save_player_settings(path, loaded);
    CHECK(load_player_settings(path, {}).movement_ruleset == "upstream");
}

TEST_CASE("Video settings accept only supported modes and preserve older defaults")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "video-settings/settings.json";
    for (bool enabled : {false, true}) {
        PlayerSettings settings;
        settings.valorant_lighting = enabled;
        settings.frame_warp = enabled;
        settings.skybox = enabled;
        settings.show_network_rtt = enabled;
        settings.discord_presence = enabled;
        settings.show_packet_loss = enabled;
        settings.map_vfx = enabled;
        settings.map_vfx_density = 0.52f;
        save_player_settings(path, settings);
        PlayerSettings defaults;
        defaults.valorant_lighting = !enabled;
        defaults.frame_warp = !enabled;
        defaults.skybox = !enabled;
        defaults.show_network_rtt = !enabled;
        defaults.discord_presence = !enabled;
        defaults.show_packet_loss = !enabled;
        defaults.map_vfx = !enabled;
        const auto loaded = load_player_settings(path, defaults);
        CHECK(loaded.valorant_lighting == enabled);
        CHECK(loaded.frame_warp == enabled);
        CHECK(loaded.skybox == enabled);
        CHECK(loaded.show_network_rtt == enabled);
        CHECK(loaded.discord_presence == enabled);
        CHECK(loaded.show_packet_loss == enabled);
        CHECK(loaded.map_vfx == enabled);
        CHECK(loaded.map_vfx_density == 0.52f);
    }
    for (int aa : {0, 1, 2, 3}) {
        for (int af : {1, 2, 4, 8, 16}) {
            PlayerSettings settings;
            settings.anti_aliasing = aa;
            settings.anisotropic_filtering = af;
            save_player_settings(path, settings);
            const auto loaded = load_player_settings(path, {});
            CHECK(loaded.anti_aliasing == aa);
            CHECK(loaded.anisotropic_filtering == af);
        }
    }
    for (const auto& bad : {"-1", "17", "3.5", "null", "true", "\"4\"", "{}"}) {
        std::ofstream(path) << "{\"anti_aliasing\":" << bad
                            << ",\"anisotropic_filtering\":" << bad << "}";
        const auto loaded = load_player_settings(path, {});
        CHECK(loaded.anti_aliasing == 0);
        CHECK(loaded.anisotropic_filtering == 1);
    }
    std::ofstream(path) << R"({"anisotropic_filtering":3})";
    CHECK(load_player_settings(path, {}).anisotropic_filtering == 1);
    CHECK_FALSE(load_player_settings(path, {}).frame_warp);
    CHECK(network_buffering_ticks(0) == 1);
    CHECK(network_buffering_ticks(1) == 2);
    CHECK(network_buffering_ticks(2) == 4);
    for (int mode : {0, 1, 2}) {
        PlayerSettings settings;
        settings.network_buffering = mode;
        save_player_settings(path, settings);
        CHECK(load_player_settings(path, {}).network_buffering == mode);
    }
    for (const auto& bad : {"-1", "3", "1.5", "null", "true", "\"1\""}) {
        std::ofstream(path) << "{\"network_buffering\":" << bad << "}";
        CHECK(load_player_settings(path, {}).network_buffering == 0);
    }
    std::ofstream(path) << "{}";
    const auto old = load_player_settings(path, {});
    CHECK(old.anti_aliasing == 0);
    CHECK(old.anisotropic_filtering == 1);
    CHECK(old.movement_ruleset == "valorant");
    CHECK_FALSE(old.valorant_lighting);
    CHECK(old.skybox);
    CHECK(old.limit_fps_background);
    CHECK(old.max_fps_background == 30);
    auto changed = old;
    changed.limit_fps_background = false;
    changed.max_fps_background = 60;
    save_player_settings(path, changed);
    const auto saved = load_player_settings(path, {});
    CHECK_FALSE(saved.limit_fps_background);
    CHECK(saved.max_fps_background == 60);
    CHECK(old.show_network_rtt);
    CHECK_FALSE(old.show_packet_loss);
}

TEST_CASE("Video shadow settings round-trip and retain defaults for invalid values")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "video-shadow-settings/settings.json";
    for (int mode : {0, 1}) {
        for (bool enabled : {false, true}) {
            PlayerSettings values;
            values.shadow_cascades = enabled;
            values.ssao = !enabled;
            values.agent_shadows = mode;
            save_player_settings(path, values);
            PlayerSettings defaults;
            defaults.shadow_cascades = !enabled;
            defaults.ssao = enabled;
            defaults.agent_shadows = (mode + 1) % 2;
            const auto loaded = load_player_settings(path, defaults);
            CHECK(loaded.shadow_cascades == values.shadow_cascades);
            CHECK(loaded.ssao == values.ssao);
            CHECK(loaded.agent_shadows == mode);
        }
    }
    for (const auto json : {R"({})", R"({"video":false})",
                            R"({"video":{"shadow_cascades":"off","ssao":0,"agent_shadows":"invalid"}})",
                            R"({"video":{"agent_shadows":1}})"}) {
        std::ofstream(path) << json;
        const auto loaded = load_player_settings(path, {});
        CHECK(loaded.shadow_cascades);
        CHECK(loaded.ssao);
        CHECK(loaded.agent_shadows == 1);
    }
    std::ofstream(path) << R"({"video":{"agent_shadows":"capsules"}})";
    const auto migrated = load_player_settings(path, {});
    CHECK(migrated.agent_shadows == 1);
    save_player_settings(path, migrated);
    CHECK(av::read_json(path).at("video").at("agent_shadows") == "blob");
}

TEST_CASE("1.5.0 video split settings keep upstream defaults and migrate Potato")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "video-split-settings/settings.json";
    fs::create_directories(path.parent_path());
    CHECK(map_lamps_key == "aim-map-lamps-v1");
    CHECK(map_textures_key == "aim-map-textures-v1");
    CHECK(map_culling_key == "aim-map-culling-v1");
    CHECK(bot_ragdoll_key == "aim-bot-ragdoll-v1");
    CHECK(potato_key == "aim-potato-v1");

    std::ofstream(path) << "{}";
    const auto defaults = load_player_settings(path, {});
    CHECK_FALSE(defaults.few_map_lamps);
    CHECK_FALSE(defaults.flat_map_textures);
    CHECK(defaults.map_culling);
    CHECK_FALSE(defaults.profile_passes);
    CHECK(defaults.bot_ragdoll);
    CHECK(defaults.sun_shadows);
    const auto normal = video_split_effect(video_split_settings(defaults));
    CHECK(normal.point_lamps == 10);
    CHECK(normal.spot_lamps == 4);
    CHECK(normal.map_culling);
    CHECK_FALSE(normal.flat_textures);
    CHECK(normal.bot_ragdoll);
    CHECK(normal.sun_shadows);

    for (const bool value : {false, true}) {
        PlayerSettings settings;
        settings.few_map_lamps = value;
        settings.flat_map_textures = value;
        settings.map_culling = value;
        settings.profile_passes = value;
        settings.bot_ragdoll = value;
        settings.sun_shadows = value;
        save_player_settings(path, settings);
        const auto loaded = load_player_settings(path, {});
        CHECK(loaded.few_map_lamps == value);
        CHECK(loaded.flat_map_textures == value);
        CHECK(loaded.map_culling == value);
        CHECK(loaded.profile_passes == value);
        CHECK(loaded.bot_ragdoll == value);
        CHECK(loaded.sun_shadows == value);
    }
    PlayerSettings saved;
    saved.few_map_lamps = true;
    saved.flat_map_textures = true;
    save_player_settings(path, saved);
    const auto doc = av::read_json(path);
    CHECK(doc.at("video").at("map_lamps") == "few");
    CHECK(doc.at("video").at("map_textures") == "flat");

    VideoSplitSettings few;
    few.few_map_lamps = true;
    const auto few_effect = video_split_effect(few);
    CHECK(few_effect.point_lamps == 2);
    CHECK(few_effect.spot_lamps == 0);
    VideoSplitSettings off;
    off.flat_map_textures = true;
    off.map_culling = false;
    off.bot_ragdoll = false;
    off.sun_shadows = false;
    const auto off_effect = video_split_effect(off);
    CHECK(off_effect.flat_textures);
    CHECK_FALSE(off_effect.map_culling);
    CHECK_FALSE(off_effect.bot_ragdoll);
    CHECK_FALSE(off_effect.sun_shadows);

    for (const auto& potato : {R"({"potato":true})",
                               R"({"potatoMode":true})",
                               R"({"video":{"potato":true}})"}) {
        std::ofstream(path) << potato;
        const auto migrated = load_player_settings(path, {});
        CHECK(migrated.few_map_lamps);
        CHECK(migrated.map_culling);
        CHECK_FALSE(migrated.sun_shadows);
        CHECK(migrated.bot_ragdoll);
        CHECK_FALSE(migrated.flat_map_textures);
        CHECK(migrated.anti_aliasing == 0);
        CHECK(migrated.interface_mode == InterfaceMode::performance);
    }
    std::ofstream(path) <<
        R"({"video":{"map_lamps":"bogus","map_textures":3,"map_culling":"off","bot_ragdoll":0,"sun_shadows":1}})";
    const auto invalid = load_player_settings(path, {});
    CHECK_FALSE(invalid.few_map_lamps);
    CHECK_FALSE(invalid.flat_map_textures);
    CHECK(invalid.map_culling);
    CHECK(invalid.bot_ragdoll);
    CHECK(invalid.sun_shadows);
}

TEST_CASE("Smooth aim setting defaults off and persists")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "smooth-aim/settings.json";
    fs::create_directories(path.parent_path());
    CHECK(smooth_aim_key == "aim-smooth-aim-v1");

    std::ofstream(path) << "{}";
    CHECK_FALSE(load_player_settings(path, {}).smooth_aim);

    PlayerSettings settings;
    settings.smooth_aim = true;
    save_player_settings(path, settings);
    CHECK(load_player_settings(path, {}).smooth_aim);
    CHECK(av::read_json(path).at("video").at("smooth_aim") == true);

    std::ofstream(path) << R"({"video":{"smooth_aim":false}})";
    CHECK_FALSE(load_player_settings(path, {}).smooth_aim);

    std::ofstream(path) << R"({"video":{"smooth_aim":"bogus"}})";
    CHECK_FALSE(load_player_settings(path, {}).smooth_aim);
}

TEST_CASE("The retired raw input buffer key is ignored and dropped on the next save")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "raw-input-buffer/settings.json";
    fs::create_directories(path.parent_path());

    for (const char* legacy : {R"({"raw_input_buffer":false,"vsync":true})",
                               R"({"raw_input_buffer":true,"vsync":true})",
                               R"({"raw_input_buffer":"bogus","vsync":true})"}) {
        std::ofstream(path) << legacy;
        const auto loaded = load_player_settings(path, {});
        CHECK(loaded.vsync);
        CHECK_FALSE(loaded.smooth_aim);
        save_player_settings(path, loaded);
        const auto saved = av::read_json(path);
        CHECK_FALSE(saved.contains("raw_input_buffer"));
        // A second load and save changes nothing, so the migration never repeats.
        CHECK(load_player_settings(path, {}).vsync);
    }
}

TEST_CASE("3D render scale keeps upstream values and persists")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "render-scale/settings.json";
    fs::create_directories(path.parent_path());

    CHECK(render_scale_options.size() == 4);
    CHECK(render_scale_options[0] == .5);
    CHECK(render_scale_options[1] == .75);
    CHECK(render_scale_options[2] == 1.);
    CHECK(render_scale_options[3] == 1.25);
    CHECK(render_scale_default == 1.);
    for (const double option : render_scale_options) CHECK(valid_render_scale(option));
    CHECK_FALSE(valid_render_scale(.6));
    CHECK_FALSE(valid_render_scale(.25));
    CHECK_FALSE(valid_render_scale(0));

    // renderSize rounds the window extent and keeps at least one pixel.
    const auto native = render_scale_layout(1920, 1080, 1.);
    CHECK(native.scene_width == 1920);
    CHECK(native.scene_height == 1080);
    CHECK(native.hud_width == 1920);
    CHECK(native.hud_height == 1080);
    const auto half = render_scale_layout(1920, 1080, .5);
    CHECK(half.scene_width == 960);
    CHECK(half.scene_height == 540);
    CHECK(half.hud_width == 1920);
    CHECK(half.hud_height == 1080);
    const auto three_quarters = render_scale_layout(1366, 768, .75);
    CHECK(three_quarters.scene_width == 1025);
    CHECK(three_quarters.scene_height == 576);
    CHECK(three_quarters.hud_width == 1366);
    CHECK(three_quarters.hud_height == 768);
    const auto super = render_scale_layout(1920, 1080, 1.25);
    CHECK(super.scene_width == 2400);
    CHECK(super.scene_height == 1350);
    CHECK(super.hud_width == 1920);
    CHECK(super.hud_height == 1080);
    const auto tiny = render_scale_layout(1, 1, .5);
    CHECK(tiny.scene_width == 1);
    CHECK(tiny.scene_height == 1);
    const auto empty = render_scale_layout(0, 0, 1.);
    CHECK(empty.scene_width == 1);
    CHECK(empty.hud_width == 1);

    // The HUD and menu pass always fills the back buffer, whatever the scale.
    for (const double option : render_scale_options) {
        const auto layout = render_scale_layout(2560, 1440, option);
        CHECK(layout.hud_width == 2560);
        CHECK(layout.hud_height == 1440);
    }

    const auto hint = render_scale_hint(960, 540);
    CHECK(hint.find("Lower is faster but blurrier") == 0);
    CHECK(hint.ends_with(". Current render 960x540"));
    CHECK(render_scale_hint(0, 0).find("Current render") == std::string::npos);

    std::ofstream(path) << "{}";
    CHECK(load_player_settings(path, {}).render_scale == 1.);
    for (const double option : render_scale_options) {
        PlayerSettings settings;
        CHECK(settings.render_scale == 1.);
        settings.render_scale = option;
        save_player_settings(path, settings);
        CHECK(av::read_json(path).at("video").at("render_scale") == option);
        CHECK(load_player_settings(path, {}).render_scale == option);
    }
    std::ofstream(path) << R"({"video":{"render_scale":0.6}})";
    CHECK(load_player_settings(path, {}).render_scale == 1.);
    std::ofstream(path) << R"({"video":{"render_scale":"bogus"}})";
    CHECK(load_player_settings(path, {}).render_scale == 1.);
}

TEST_CASE("Performance counter keeps upstream modes and persists")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "performance-counter/settings.json";
    fs::create_directories(path.parent_path());
    CHECK(performance_counter_key == "aim-frame-meter-v2");
    CHECK(performance_counter_mode_key == "aim-frame-meter-mode");

    // app/frame-meter.js:26-31 @91eb5be: with nothing saved, the counter is on
    // in its compact mode.
    std::ofstream(path) << "{}";
    CHECK(load_player_settings(path, {}).performance_counter == 1);

    PlayerSettings settings;
    settings.performance_counter = 2;
    save_player_settings(path, settings);
    CHECK(av::read_json(path).at("video").at("performance_counter") == "details");
    CHECK(load_player_settings(path, {}).performance_counter == 2);

    for (const auto& [saved, mode] : std::array<std::pair<const char*, int>, 3>{
             std::pair{"off", 0}, std::pair{"on", 1}, std::pair{"details", 2}}) {
        std::ofstream(path) << R"({"video":{"performance_counter":")" << saved << R"("}})";
        CHECK(load_player_settings(path, {}).performance_counter == mode);
    }

    std::ofstream(path) << R"({"video":{"performance_counter":"bogus"}})";
    CHECK(load_player_settings(path, {}).performance_counter == 1);
    std::ofstream(path) << R"({"video":{"performance_counter":2}})";
    CHECK(load_player_settings(path, {}).performance_counter == 1);
}

TEST_CASE("S14a video settings round-trip with legacy defaults")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "video-s14a/settings.json";
    PlayerSettings settings;
    settings.shot_graph = ShotGraphMode::numbers;
    settings.movement_hud = MovementHudMode::pacer;
    settings.easy_angle_aids.wall_lines = true; // Legacy in-memory opt-in must not persist.
    settings.angle_aids.height_tick = true;
    settings.tracers.custom = true;
    settings.tracers.player.frequency = 5;
    settings.tracers.enemy.enabled = true;
    settings.tracers.skins[1].width = .053;
    save_player_settings(path, settings);
    const auto saved = load_player_settings(path, {});
    CHECK(saved.shot_graph == ShotGraphMode::numbers);
    CHECK(saved.movement_hud == MovementHudMode::pacer);
    CHECK_FALSE(saved.easy_angle_aids.wall_lines);
    CHECK(saved.angle_aids.height_tick);
    CHECK(saved.tracers.custom);
    CHECK(saved.tracers.player.frequency == 5);
    CHECK(saved.tracers.enemy.enabled);
    CHECK(saved.tracers.player_look("rgx-vandal-blue").width == doctest::Approx(.053));

    std::ofstream(path) << R"({"shootingErrorGraph":"bad","movementHud":"bad","bulletTracers":{"player":{"color":"bad","width":8}}})";
    const auto legacy = load_player_settings(path, {});
    CHECK(legacy.shot_graph == ShotGraphMode::off);
    CHECK(legacy.movement_hud == MovementHudMode::off);
    CHECK_FALSE(legacy.easy_angle_aids.wall_lines);
    CHECK_FALSE(legacy.angle_aids.any());
    CHECK_FALSE(legacy.tracers.custom);
    CHECK(legacy.tracers.player.color == settings.tracers.player.color);
    CHECK(legacy.tracers.player.width == doctest::Approx(.12));
}

TEST_CASE("Kill banner, bullet tracers and KAY/O arms always load enabled")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "always-on-settings/settings.json";
    fs::create_directories(path.parent_path());
    for (const auto legacy : {R"({})", R"({"viewmodel":false})",
                             R"({"viewmodel":{"kayo_arms":"off"}})"}) {
        std::ofstream(path) << legacy;
        CHECK(load_player_settings(path, {}).kayo_arms);
    }
    std::ofstream(path)
        << R"({"killBanner":false,"viewmodel":{"kayo_arms":false},)"
           R"("bulletTracers":{"enabled":false,"player":{"enabled":false}}})";
    PlayerSettings defaults;
    defaults.killBanner = false;
    defaults.kayo_arms = false;
    defaults.tracers.enabled = false;
    const auto loaded = load_player_settings(path, defaults);
    CHECK(loaded.killBanner);
    CHECK(loaded.kayo_arms);
    CHECK(loaded.tracers.enabled);
    CHECK_FALSE(loaded.tracers.player.enabled);
}

namespace aimval { HANDLE open_valorant_settings(const fs::path& file); }

TEST_CASE("VALORANT settings file sharing permits another process to rename and delete")
{
    const auto folder = fs::path(AV_TEST_SCRATCH) / ("settings-import-share-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(folder);
    const auto source = folder / "RiotUserSettings.ini";
    const auto renamed = folder / "moved.ini";
    fs::remove(renamed);
    std::ofstream(source) << "[Settings]\n";
    const std::unique_ptr<void, decltype(&CloseHandle)> held(
        aimval::open_valorant_settings(source), CloseHandle);

    // A child performs the rename and deletion while the import's read handle is open.
    std::wstring command = L"cmd.exe /d /c move /y RiotUserSettings.ini moved.ini && del moved.ini";
    STARTUPINFOW startup{sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION child{};
    REQUIRE(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                           nullptr, folder.c_str(), &startup, &child));
    CloseHandle(child.hThread);
    const std::unique_ptr<void, decltype(&CloseHandle)> process(child.hProcess, CloseHandle);
    REQUIRE(WaitForSingleObject(process.get(), 5000) == WAIT_OBJECT_0);
    DWORD result{};
    REQUIRE(GetExitCodeProcess(process.get(), &result));
    CHECK(result == 0);
    CHECK_FALSE(fs::exists(source));
    CHECK_FALSE(fs::exists(renamed));
}

TEST_CASE("VALORANT settings file sharing reports an exclusive lock")
{
    const auto folder = fs::path(AV_TEST_SCRATCH) / ("settings-import-exclusive-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(folder);
    const auto source = folder / "RiotUserSettings.ini";
    std::ofstream(source) << "[Settings]\nEAresFloatSettingName::MouseSensitivity=0.39\n";
    const auto handle = CreateFileW(source.c_str(), GENERIC_WRITE, 0, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);
    const std::unique_ptr<void, decltype(&CloseHandle)> held(handle, CloseHandle);
    PlayerSettings settings;
    CHECK_THROWS_WITH(import_valorant({source}, settings),
        "The settings file is locked by another application. Close it and retry.");
}

TEST_CASE("VALORANT import reads copies from a single fixture account")
{
    const auto account = fs::path(AV_TEST_SCRATCH) / "valorant-import/account";
    const auto riot = account / "Windows/RiotUserSettings.ini";
    const auto overrides = account / "WindowsClient/BackupKeybinds.json";
    fs::create_directories(riot.parent_path());
    fs::create_directories(overrides.parent_path());
    // Use a quoted JSON string, matching the config's double-encoded profile.
    const auto encoded = nlohmann::json(
        R"({"currentProfile":0,"profiles":[{"primary":{"bHasOutline":false,"innerLines":{"lineLength":4}}}]})"
    ).dump();
    const std::string source = "\xef\xbb\xbf[Settings]\n"
        "EAresFloatSettingName::MouseSensitivity=0.39\n"
        "EAresFloatSettingName::MouseSensitivityADS=0.921234\n"
        "EAresFloatSettingName::MouseSensitivityZoomed=NaN\n"
        "EAresStringSettingName::SavedCrosshairProfileData=" + encoded + "\n";
    std::ofstream(riot, std::ios::binary) << source;
    std::ofstream(overrides) << R"({"actionMappings":[
        {"name":"Jump","key":"MouseScrollUp","bindIndex":1},
        {"name":"Jump","key":"G","bindIndex":0,"ctrl":true},
        {"name":"Fire","key":"None","bindIndex":0}
    ]})";
    PlayerSettings settings;
    settings.binds = {{"jump", {32}}, {"fire", {1}}};
    REQUIRE(import_valorant({riot, overrides}, settings));
    CHECK(settings.sensitivity == .39);
    CHECK(settings.ads == .921);
    CHECK(settings.scope == 1);
    CHECK(settings.crosshair.at("outlines") == false);
    CHECK(settings.crosshair.at("innerLength") == 4);
    CHECK(settings.binds.at("jump") == nlohmann::json({32, 255}));
    CHECK(settings.binds.at("fire") == nlohmann::json::array({0}));
    std::ifstream stored(riot, std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(stored), {}) == source);
    CHECK_THROWS(import_valorant({riot, riot}, settings));
    CHECK(settings.sensitivity == .39);
}

TEST_CASE("Overlay movement polls rebound keys and excludes combat and mouse buttons")
{
    const nlohmann::json binds = {{"moveForward", {87, 73}}, {"fire", {1, 70}}, {"jump", {32, 2}}};
    const auto sample = overlay_movement(binds, [](unsigned key) { return key == 73; });
    REQUIRE(sample.edges.size() == 3);
    CHECK_FALSE(sample.edges[0].down);
    CHECK(sample.edges[1].key == 73);
    CHECK(sample.edges[1].down);
    CHECK(sample.edges[2].key == 32);
}

TEST_CASE("Match overlay closes on Escape and only Leave exits")
{
    MatchOverlayState overlay;
    CHECK_FALSE(overlay.open);
    CHECK_FALSE(overlay.visible());
    CHECK_FALSE(overlay.blocks_gameplay());
    CHECK_FALSE(overlay.enter_settings());

    overlay.toggle();
    CHECK(overlay.open);
    CHECK(overlay.visible());
    CHECK(overlay.blocks_gameplay());

    REQUIRE(overlay.enter_settings());
    CHECK(overlay.settings);
    CHECK_FALSE(overlay.visible());
    CHECK(overlay.blocks_gameplay());

    overlay.leave_settings();
    CHECK_FALSE(overlay.settings);
    CHECK(overlay.visible());

    overlay.toggle();
    CHECK_FALSE(overlay.open);
    CHECK_FALSE(overlay.blocks_gameplay());

    overlay.toggle();
    overlay.close();
    CHECK_FALSE(overlay.open);
    CHECK_FALSE(overlay.visible());
    CHECK_FALSE(overlay.settings);
}

TEST_CASE("S38 nextBotXray defaults, presets, and persistence")
{
    const PlayerSettings defaults;
    CHECK(defaults.easy_angle_aids.kill_order);
    CHECK(defaults.easy_angle_aids.height_tick);
    CHECK_FALSE(defaults.easy_angle_aids.wall_lines);
    CHECK_FALSE(defaults.easy_angle_aids.next_bot_xray);
    CHECK_FALSE(defaults.angle_aids.any());
    CHECK_FALSE(defaults.angle_aids.next_bot_xray);

    const auto off = angle_aids_preset("off");
    CHECK_FALSE(off.easy.any());
    CHECK_FALSE(off.other.any());
    CHECK_FALSE(off.easy.next_bot_xray);
    CHECK_FALSE(off.other.next_bot_xray);

    const auto easy = angle_aids_preset("easy");
    CHECK(easy.easy == defaults.easy_angle_aids);
    CHECK(easy.other == defaults.angle_aids);
    CHECK_FALSE(easy.easy.next_bot_xray);
    CHECK_FALSE(easy.other.next_bot_xray);

    const auto hard = angle_aids_preset("hard");
    CHECK_FALSE(hard.easy.any());
    CHECK_FALSE(hard.easy.next_bot_xray);
    CHECK(hard.other.kill_order);
    CHECK(hard.other.height_tick);
    CHECK_FALSE(hard.other.wall_lines);
    CHECK(hard.other.next_bot_xray);

    const auto all = angle_aids_preset("all");
    CHECK(all.easy.kill_order);
    CHECK(all.easy.height_tick);
    CHECK_FALSE(all.easy.wall_lines);
    CHECK(all.easy.next_bot_xray);
    CHECK(all.other == all.easy);

    const auto path = fs::path(AV_TEST_SCRATCH) / "s38-xray-settings/settings.json";
    PlayerSettings custom;
    custom.easy_angle_aids = all.easy;
    custom.angle_aids.next_bot_xray = true;
    save_player_settings(path, custom);
    const auto reloaded = load_player_settings(path, {});
    CHECK(reloaded.easy_angle_aids.next_bot_xray);
    CHECK(reloaded.angle_aids.next_bot_xray);
    CHECK(reloaded.angle_aids.any());

    std::ofstream(path) << R"({"angleAids":{"easy":{"killOrder":true,"aimLine":true,"headLines":true},"other":{}}})";
    const auto legacy = load_player_settings(path, {});
    CHECK_FALSE(legacy.easy_angle_aids.next_bot_xray);
    CHECK_FALSE(legacy.angle_aids.next_bot_xray);
}

TEST_CASE("S44 Interface mode persists and Compatibility preset sets and restores choices")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "s44-compat-interface/settings.json";
    fs::create_directories(path.parent_path());
    CHECK(interface_mode_key == "es-ui-mode");
    CHECK(compat_prev_key == "aim-compat-prev-v1");

    std::ofstream(path) << "{}";
    const auto defaults = load_player_settings(path, {});
    CHECK(defaults.interface_mode == InterfaceMode::enhanced);
    CHECK(defaults.graphics_preset == GraphicsPreset::balanced);
    CHECK(effective_graphics_preset(defaults) == GraphicsPreset::balanced);
    CHECK_FALSE(defaults.compat_prev.has_value());

    for (const auto mode : {InterfaceMode::performance, InterfaceMode::enhanced}) {
        PlayerSettings settings;
        settings.interface_mode = mode;
        save_player_settings(path, settings);
        const auto reloaded = load_player_settings(path, {});
        CHECK(reloaded.interface_mode == mode);
        CHECK(av::read_json(path).at("video").at("interface_mode") ==
              interface_mode_name(mode));
    }

    std::ofstream(path) << R"({"video":{"interface_mode":"bogus","graphics_preset":"bogus"}})";
    const auto invalid = load_player_settings(path, {});
    CHECK(invalid.interface_mode == InterfaceMode::enhanced);
    CHECK(invalid.graphics_preset == GraphicsPreset::balanced);

    // Compatibility sets weak-PC choices while preserving display/resolution,
    // and picking another preset restores untouched prior choices.
    PlayerSettings s;
    s.borderless = false;
    s.monitor = 2;
    s.sun_shadows = true;
    s.anti_aliasing = 3; // AimVal MSAA 4x
    s.few_map_lamps = false;
    s.map_culling = false;
    s.interface_mode = InterfaceMode::enhanced;

    apply_graphics_preset(s, GraphicsPreset::compat);
    CHECK_FALSE(s.borderless);
    CHECK(s.monitor == 2);
    CHECK_FALSE(s.sun_shadows);
    CHECK(s.anti_aliasing == 0);
    CHECK(s.few_map_lamps);
    const auto compat_effect = video_split_effect(video_split_settings(s));
    CHECK(compat_effect.point_lamps == 2);
    CHECK(compat_effect.spot_lamps == 0);
    CHECK(s.map_culling);
    CHECK(s.interface_mode == InterfaceMode::performance);
    CHECK(effective_graphics_preset(s) == GraphicsPreset::compat);
    REQUIRE(s.compat_prev.has_value());

    save_player_settings(path, s);
    s = load_player_settings(path, {});
    CHECK(effective_graphics_preset(s) == GraphicsPreset::compat);
    REQUIRE(s.compat_prev.has_value());

    // Switching to Balanced restores all prior choices and turns sun shadows on.
    apply_graphics_preset(s, GraphicsPreset::balanced);
    CHECK(s.sun_shadows);
    CHECK(s.anti_aliasing == 3);
    CHECK_FALSE(s.few_map_lamps);
    CHECK_FALSE(s.map_culling);
    CHECK(s.interface_mode == InterfaceMode::enhanced);
    CHECK_FALSE(s.compat_prev.has_value());
    CHECK(effective_graphics_preset(s) == GraphicsPreset::balanced);

    // Switching to Performance restores prior non-shadow choices and turns shadows off.
    apply_graphics_preset(s, GraphicsPreset::compat);
    apply_graphics_preset(s, GraphicsPreset::performance);
    CHECK_FALSE(s.sun_shadows);
    CHECK(s.anti_aliasing == 3);
    CHECK_FALSE(s.few_map_lamps);
    CHECK_FALSE(s.map_culling);
    CHECK(s.interface_mode == InterfaceMode::enhanced);
    CHECK_FALSE(s.compat_prev.has_value());
    CHECK(effective_graphics_preset(s) == GraphicsPreset::performance);

    // Choices edited manually while Compatibility is active are kept on restore,
    // and re-picking Compatibility does not overwrite the saved pre-Compatibility snapshot.
    apply_graphics_preset(s, GraphicsPreset::compat);
    s.anti_aliasing = 1; // Player picks FXAA manually.
    CHECK(effective_graphics_preset(s) == GraphicsPreset::custom);
    save_player_settings(path, s);
    s = load_player_settings(path, {});
    CHECK(effective_graphics_preset(s) == GraphicsPreset::custom);
    REQUIRE(s.compat_prev.has_value());
    apply_graphics_preset(s, GraphicsPreset::compat);
    CHECK(s.anti_aliasing == 0);
    CHECK(s.compat_prev->anti_aliasing == 3);
    s.anti_aliasing = 1;
    apply_graphics_preset(s, GraphicsPreset::quality);
    CHECK(s.sun_shadows);
    CHECK(s.anti_aliasing == 1);
    CHECK_FALSE(s.few_map_lamps);
    CHECK_FALSE(s.map_culling);
    CHECK(s.interface_mode == InterfaceMode::enhanced);
    CHECK_FALSE(s.compat_prev.has_value());
    CHECK(effective_graphics_preset(s) == GraphicsPreset::quality);
}

TEST_CASE("Map-specific drills do not offer other maps in the match overlay")
{
    const std::array<std::string_view, 3> maps{"ascent", "duality", "triad"};
    const auto specific = local_available_maps(true, "ascent", maps);
    CHECK(specific.empty());

    const auto local_free = local_available_maps(false, "ascent", maps);
    REQUIRE(local_free.size() == 2);
    CHECK(local_free[0] == "duality");
    CHECK(local_free[1] == "triad");
}

TEST_CASE("VALORANT import reads display settings, profiles and resolves bind conflicts")
{
    const auto account = fs::path(AV_TEST_SCRATCH) / "valorant-import-wizard/account";
    const auto riot = account / "Windows/RiotUserSettings.ini";
    const auto display = account / "WindowsClient/GameUserSettings.ini";
    const auto overrides = account / "WindowsClient/BackupKeybinds.json";
    fs::create_directories(riot.parent_path());
    fs::create_directories(display.parent_path());
    const auto profiles = nlohmann::json(
        R"({"currentProfile":1,"profiles":[{"profileName":"One","primary":{"innerLines":{"lineLength":2}}},{"profileName":"Two","primary":{"innerLines":{"lineLength":7}}},{"profileName":"Bad"}]})"
    ).dump();
    std::ofstream(riot, std::ios::binary)
        << "[Settings]\n"
           "EAresFloatSettingName::OverallVolume=0.5\n"
           "EAresBoolSettingName::LeftHanded=True\n"
           "EAresBoolSettingName::InvertMouse=True\n"
           "EAresBoolSettingName::DefaultToWalk=maybe\n"
           "EAresBoolSettingName::ShowBulletTracers=False\n"
           "EAresIntSettingName::ColorBlindMode=1\n"
           "EAresStringSettingName::SavedCrosshairProfileData=" + profiles + "\n";
    std::ofstream(display, std::ios::binary)
        << "[/Script/ShooterGame.ShooterGameUserSettings]\n"
           "bUseVSync=True\nbShouldLetterbox=False\n"
           "ResolutionSizeX=1280\nResolutionSizeY=960\nFrameRateLimit=240\n";
    std::ofstream(overrides, std::ios::binary)
        << R"({"actionMappings":[{"name":"Use","key":"E","bindIndex":0}],"axisMappings":[{}]})";

    PlayerSettings settings;
    settings.binds = {{"use", {'F', 'G'}}, {"ability3", {'E'}}, {"exit", {27}}};
    const auto parsed = read_valorant({riot, display, overrides});
    REQUIRE(parsed.profiles.size() == 2);
    CHECK(parsed.active_profile() == 1);
    CHECK(parsed.unhandled == 2);
    const auto warned = [&](std::string_view text) {
        return std::ranges::any_of(parsed.warnings, [&](const auto& warning) {
            return warning.find(text) != std::string::npos;
        });
    };
    CHECK(warned("Default movement: walk: invalid boolean"));
    CHECK(warned("Aspect ratio method (fill)"));
    CHECK(warned("Render resolution 1280x960"));
    CHECK(warned("Skipped an invalid crosshair profile."));

    const auto next = parsed.apply(settings, 0);
    CHECK(next.volume == doctest::Approx(0.5f));
    CHECK(next.left_handed);
    CHECK(next.invert_mouse_y);
    CHECK_FALSE(next.default_to_walk);
    CHECK_FALSE(next.tracers.enabled);
    CHECK(next.enemy_highlight == 1);
    CHECK(next.vsync);
    CHECK(next.crosshair.at("innerLength") == 2);
    CHECK(next.binds.at("use") == nlohmann::json({int('E'), int('G')}));
    CHECK(next.binds.at("ability3") == nlohmann::json::array({0}));

    const auto path = account.parent_path() / "settings.json";
    save_player_settings(path, next);
    const auto reloaded = load_player_settings(path, PlayerSettings{});
    CHECK(reloaded.vsync);
    CHECK(reloaded.invert_mouse_y);

    std::ofstream(display, std::ios::binary)
        << "[/Script/ShooterGame.ShooterGameUserSettings]\n"
           "bUseVSync=1\nResolutionSizeX=12\nResolutionSizeY=960\n";
    const auto bad = read_valorant({display});
    CHECK(bad.changes.empty());
}
TEST_CASE("buy menu consumes Escape and the configured buy binding")
{
    using aimval::BuyMenuKey;
    using aimval::buy_menu_key;
    constexpr unsigned escape = 0x1b;
    const nlohmann::json binds{{"buyMenu", {'B', 'P', "unbound"}}};
    CHECK(buy_menu_key(true, binds, escape, false) == BuyMenuKey::close);
    CHECK(buy_menu_key(true, binds, 'B', false) == BuyMenuKey::close);
    CHECK(buy_menu_key(true, binds, 'P', false) == BuyMenuKey::close);
    CHECK(buy_menu_key(true, binds, escape, true) == BuyMenuKey::swallow);
    CHECK(buy_menu_key(true, binds, 'B', true) == BuyMenuKey::swallow);
    CHECK(buy_menu_key(true, binds, 'F', false) == BuyMenuKey::pass);
    CHECK(buy_menu_key(false, binds, escape, false) == BuyMenuKey::pass);
    CHECK(buy_menu_key(false, binds, 'B', false) == BuyMenuKey::pass);
}

TEST_CASE("Competitive low profile locks legacy lighting but preserves player preferences")
{
    aimval::PlayerSettings s;
    s.sensitivity = .23;
    s.monitor = 2;
    s.cap = 480;
    s.anti_aliasing = 3;
    s.flat_map_textures = true;
    s.ssao = true;
    s.skybox = false;
    s.profile_passes = true;
    aimval::enforce_competitive_lighting(s);
    CHECK(s.valorant_lighting);
    CHECK(s.skybox);
    CHECK_FALSE(s.ssao);
    CHECK_FALSE(s.flat_map_textures);
    CHECK_FALSE(s.profile_passes);
    CHECK(s.map_vfx);
    CHECK(s.map_culling);
    CHECK(s.anti_aliasing == 3);
    aimval::apply_competitive_low_profile(s);
    CHECK(s.anti_aliasing == 0);
    CHECK(s.anisotropic_filtering == 1);
    CHECK(s.render_scale == 1.);
    CHECK(s.sensitivity == .23);
    CHECK(s.monitor == 2);
    CHECK(s.cap == 480);
}

TEST_CASE("Competitive low normalization preserves saved display, input, crosshair, binds and network preferences")
{
    aimval::PlayerSettings s;
    s.monitor = 3;
    s.resolution_width = 2560;
    s.resolution_height = 1440;
    s.aspect_method = "valorant";
    s.screen_scaling = "fit";
    s.borderless = false;
    s.cap = 480;
    s.limit_fps_background = false;
    s.max_fps_background = 60;
    s.reflex = 2;
    s.sensitivity = .23;
    s.ads = .85;
    s.scope = .9;
    s.dpi = 1600;
    s.network_buffering = 2;
    s.crosshair = {{"color", "#00ffff"}};
    s.binds = {{"jump", {0x20, 256}}};
    s.vsync = true;
    s.render_scale = .75;
    s.anisotropic_filtering = 8;
    s.graphics_preset = aimval::GraphicsPreset::compat;
    s.few_map_lamps = true;
    s.map_vfx = false;
    s.map_vfx_density = 0.f;
    s.skybox = false;
    s.profile_passes = true;
    s.agent_shadows = 1;
    s.sun_shadows = true;
    s.shadow_cascades = true;
    for (int pass = 0; pass < 2; ++pass) {
        aimval::enforce_competitive_lighting(s);
        CHECK(s.valorant_lighting);
        CHECK(s.skybox);
        CHECK_FALSE(s.shadow_cascades);
        CHECK_FALSE(s.ssao);
        CHECK_FALSE(s.sun_shadows);
        CHECK_FALSE(s.few_map_lamps);
        CHECK_FALSE(s.flat_map_textures);
        CHECK_FALSE(s.profile_passes);
        CHECK(s.map_culling);
        CHECK(s.map_vfx);
        CHECK(s.map_vfx_density == 1.f);
        CHECK(s.agent_shadows == 0);
        CHECK(s.graphics_preset == aimval::GraphicsPreset::custom);
        CHECK_FALSE(s.compat_prev.has_value());
        CHECK(s.monitor == 3);
        CHECK(s.resolution_width == 2560);
        CHECK(s.resolution_height == 1440);
        CHECK(s.aspect_method == "valorant");
        CHECK(s.screen_scaling == "fit");
        CHECK_FALSE(s.borderless);
        CHECK(s.cap == 480);
        CHECK_FALSE(s.limit_fps_background);
        CHECK(s.max_fps_background == 60);
        CHECK(s.reflex == 2);
        CHECK(s.sensitivity == .23);
        CHECK(s.ads == .85);
        CHECK(s.scope == .9);
        CHECK(s.dpi == 1600);
        CHECK(s.network_buffering == 2);
        CHECK(s.crosshair == nlohmann::json{{"color", "#00ffff"}});
        CHECK(s.binds == nlohmann::json{{"jump", {0x20, 256}}});
        CHECK(s.vsync);
        CHECK(s.render_scale == .75);
        CHECK(s.anisotropic_filtering == 8);
    }
    aimval::apply_competitive_low_profile(s);
    CHECK_FALSE(s.vsync);
    CHECK(s.render_scale == 1.);
    CHECK(s.anisotropic_filtering == 1);
    CHECK(s.anti_aliasing == 0);
    CHECK(s.monitor == 3);
    CHECK(s.resolution_width == 2560);
    CHECK(s.resolution_height == 1440);
    CHECK(s.aspect_method == "valorant");
    CHECK(s.screen_scaling == "fit");
    CHECK_FALSE(s.borderless);
    CHECK(s.cap == 480);
    CHECK_FALSE(s.limit_fps_background);
    CHECK(s.max_fps_background == 60);
    CHECK(s.reflex == 2);
    CHECK(s.sensitivity == .23);
    CHECK(s.ads == .85);
    CHECK(s.scope == .9);
    CHECK(s.dpi == 1600);
    CHECK(s.network_buffering == 2);
    CHECK(s.crosshair == nlohmann::json{{"color", "#00ffff"}});
    CHECK(s.binds == nlohmann::json{{"jump", {0x20, 256}}});
}

namespace {

void check_competitive_low_locked(const PlayerSettings& s)
{
    CHECK(s.valorant_lighting);
    CHECK(s.skybox);
    CHECK_FALSE(s.shadow_cascades);
    CHECK_FALSE(s.ssao);
    CHECK_FALSE(s.few_map_lamps);
    CHECK_FALSE(s.flat_map_textures);
    CHECK(s.map_culling);
    CHECK_FALSE(s.sun_shadows);
    CHECK(s.map_vfx);
    CHECK(s.map_vfx_density == 1.f);
    CHECK(s.agent_shadows == 0);
    CHECK_FALSE(s.profile_passes);
    CHECK(s.graphics_preset == GraphicsPreset::custom);
    CHECK_FALSE(s.compat_prev.has_value());
}

}

TEST_CASE("Competitive low legacy settings migration persists invariants and preferences")
{
    const auto path = fs::path(AV_TEST_SCRATCH) / "competitive-low-migration/settings.json";
    fs::remove_all(path.parent_path());
    fs::create_directories(path.parent_path());
    std::ofstream(path) << R"({
        "potato": true,
        "skybox": false,
        "aim-sky-background-v1": "original",
        "valorant_lighting": false,
        "monitor": 3,
        "cap": 480,
        "sensitivity": 0.23,
        "network_buffering": 2,
        "crosshair": {"color": "#00ffff", "innerLength": 4},
        "binds": {"jump": [32, 256]},
        "video": {
            "resolution": "2560x1440",
            "ssao": true,
            "sun_shadows": true,
            "shadow_cascades": true,
            "profile_passes": true,
            "map_lamps": "few",
            "map_textures": "flat",
            "map_vfx": false,
            "map_vfx_density": 0.0,
            "agent_shadows": "blob"
        }
    })";
    PlayerSettings defaults;
    defaults.binds = {{"jump", {32}}};
    auto settings = load_player_settings(path, defaults);
    CHECK_FALSE(settings.valorant_lighting);
    CHECK_FALSE(settings.skybox);
    CHECK(settings.ssao);
    CHECK(settings.few_map_lamps);
    CHECK(settings.flat_map_textures);
    CHECK(settings.map_vfx_density == 0.f);
    CHECK(settings.agent_shadows == 1);
    enforce_competitive_lighting(settings);
    save_player_settings(path, settings);
    const auto reloaded = load_player_settings(path, defaults);
    check_competitive_low_locked(reloaded);
    CHECK(reloaded.monitor == 3);
    CHECK(reloaded.resolution_width == 2560);
    CHECK(reloaded.resolution_height == 1440);
    CHECK(reloaded.cap == 480);
    CHECK(reloaded.sensitivity == doctest::Approx(.23));
    CHECK(reloaded.network_buffering == 2);
    CHECK(reloaded.crosshair == nlohmann::json{{"color", "#00ffff"}, {"innerLength", 4}});
    CHECK(reloaded.binds == nlohmann::json{{"jump", {32, 256}}});
}

TEST_CASE("Competitive low blocks legacy lighting through VALORANT import and undo")
{
    const auto root = fs::path(AV_TEST_SCRATCH) / "competitive-low-import";
    fs::remove_all(root);
    fs::create_directories(root);
    const auto path = root / "settings.json";
    const auto riot = root / "RiotUserSettings.ini";
    std::ofstream(riot, std::ios::binary)
        << "[Settings]\n"
           "EAresFloatSettingName::MouseSensitivity=0.39\n"
           "EAresBoolSettingName::InvertMouse=True\n";
    PlayerSettings defaults;
    defaults.binds = {{"jump", {32}}};
    PlayerSettings legacy;
    legacy.monitor = 3;
    legacy.resolution_width = 2560;
    legacy.resolution_height = 1440;
    legacy.cap = 480;
    legacy.sensitivity = .23;
    legacy.network_buffering = 2;
    legacy.crosshair = {{"color", "#00ffff"}};
    legacy.binds = {{"jump", {32, 256}}};
    legacy.valorant_lighting = false;
    legacy.skybox = false;
    legacy.ssao = true;
    legacy.sun_shadows = true;
    legacy.shadow_cascades = true;
    legacy.profile_passes = true;
    legacy.few_map_lamps = true;
    legacy.flat_map_textures = true;
    legacy.map_vfx = false;
    legacy.map_vfx_density = 0.f;
    legacy.agent_shadows = 1;
    save_player_settings(path, legacy);

    const auto current = load_player_settings(path, defaults);
    REQUIRE_FALSE(current.valorant_lighting);
    const auto parsed = read_valorant({riot});
    auto imported = parsed.apply(current, 0);
    CHECK_FALSE(imported.valorant_lighting);
    enforce_competitive_lighting(imported);
    check_competitive_low_locked(imported);
    CHECK(imported.sensitivity == doctest::Approx(.39));
    CHECK(imported.invert_mouse_y);
    apply_valorant_import(path, current, imported);
    const auto after_import = load_player_settings(path, defaults);
    check_competitive_low_locked(after_import);
    CHECK(after_import.sensitivity == doctest::Approx(.39));
    CHECK(after_import.invert_mouse_y);
    CHECK(after_import.monitor == 3);
    CHECK(after_import.resolution_width == 2560);
    CHECK(after_import.resolution_height == 1440);
    CHECK(after_import.cap == 480);
    CHECK(after_import.network_buffering == 2);
    CHECK(after_import.crosshair == nlohmann::json{{"color", "#00ffff"}});
    CHECK(after_import.binds == nlohmann::json{{"jump", {32, 256}}});

    auto restored = undo_valorant_import(path, defaults);
    enforce_competitive_lighting(restored);
    check_competitive_low_locked(restored);
    save_player_settings(path, restored);
    const auto after_undo = load_player_settings(path, defaults);
    check_competitive_low_locked(after_undo);
    CHECK(after_undo.sensitivity == doctest::Approx(.23));
    CHECK(after_undo.monitor == 3);
    CHECK(after_undo.cap == 480);
    CHECK(after_undo.network_buffering == 2);
    CHECK(after_undo.binds == nlohmann::json{{"jump", {32, 256}}});
}

TEST_CASE("Competitive low original skybox uses per-map image without Autumn Field fallback")
{
    if (aimval::legacy_video_controls_enabled) {
        return;
    }
    const auto source = fs::path(AV_TEST_SOURCE_ROOT);
    if (!fs::is_regular_file(source / "assets-local/local/skies/maps/ascent.png")) {
        return;
    }
    const auto ascent = aimval::map_sky(source, L"ascent");
    REQUIRE_FALSE(ascent.path.empty());
    CHECK(ascent.path.filename() == L"ascent.png");
    CHECK(aimval::map_sky(source, L"canyon").path.empty());
}

TEST_CASE("Map height fog reads the exported UE component with UE defaults")
{
    const auto source = fs::path(AV_TEST_SOURCE_ROOT);
    const auto ascent = av::read_map_height_fog(source, "ascent");
    REQUIRE(ascent);
    CHECK(ascent->density == doctest::Approx(.2f));
    CHECK(ascent->height == doctest::Approx(1575.f));
    CHECK(ascent->directional_exponent == doctest::Approx(8.f));
    CHECK(ascent->directional_start == doctest::Approx(10000.f));
    // Summit's component omits density and falloff, so UE's constructor values apply.
    const auto plummet = av::read_map_height_fog(source, "plummet");
    REQUIRE(plummet);
    CHECK(plummet->density == doctest::Approx(.02f));
    CHECK(plummet->height_falloff == doctest::Approx(.2f));
    CHECK(plummet->max_opacity == doctest::Approx(.1f));
    const auto packed = av::height_fog_constants(ascent, false);
    CHECK(packed.color[3] == 0);
    CHECK(packed.params[0] == doctest::Approx(15.75f));
    CHECK(packed.extra[2] == doctest::Approx(.02f));
    CHECK_FALSE(av::read_map_height_fog(source, "nomap"));
}
