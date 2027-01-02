#include "av/core/json.hpp"
#include "av/sim/buy_menu.hpp"
#include "buy_menu_view.hpp"
#include "av/ui/rml_context.hpp"
#include "collection_catalog.hpp"
#include "collection_preview.hpp"
#include "av/assets/pack.hpp"
#include "combat_report.hpp"
#include "crosshair.hpp"
#include "equipment_icons.hpp"
#include "duel_preview.hpp"
#include "i18n.hpp"
#include "welcome_news.hpp"
#include "sens_tools.hpp"
#include "title_brand.hpp"
#include "title_bar_links.hpp"
#include "menu_theme.hpp"
#include "ui_preferences.hpp"
#include "valorant_preview.hpp"
#include "../../game/services/workshop.hpp"
#include "../../engine/ui/src/menu_clip_decoder.hpp"
#include "../../engine/ui/src/rml_d3d11.hpp"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Elements/ElementFormControlSelect.h>
#include <RmlUi/Core/MeshUtilities.h>
#include <doctest/doctest.h>
#include <d3d11.h>
#include <stb_image_write.h>
#include <wrl/client.h>

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;

struct OffscreenTarget {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> gpu;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
};

OffscreenTarget make_target(UINT width, UINT height)
{
    OffscreenTarget out;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &out.device, nullptr, &out.gpu)));
    D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                              D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    REQUIRE(SUCCEEDED(out.device->CreateTexture2D(&desc, nullptr, &out.texture)));
    REQUIRE(SUCCEEDED(out.device->CreateRenderTargetView(out.texture.Get(), nullptr, &out.target)));
    out.gpu->OMSetRenderTargets(1, out.target.GetAddressOf(), nullptr);
    const float clear[4]{0, 0, 0, 1};
    out.gpu->ClearRenderTargetView(out.target.Get(), clear);
    return out;
}

fs::path stage_screens_data(const fs::path& name)
{
    const auto source = fs::path(AV_TEST_SOURCE_ROOT);
    const auto staged = fs::path(AV_TEST_SCRATCH) / name / "data";
    std::error_code ignored;
    fs::remove_all(staged, ignored);
    fs::create_directories(staged / "ui" / "screens");
    fs::copy(source / "data" / "ui", staged / "ui",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    fs::copy(source / "game" / "screens" / "documents", staged / "ui" / "screens",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    return staged;
}

}

TEST_CASE("Sens tools compute eDPI, cm/360 and cross-game conversions")
{
    const auto metrics = aimval::compute_sens_metrics(0.4, 800);
    REQUIRE(metrics.valid);
    CHECK(metrics.edpi == doctest::Approx(320.0));
    CHECK(metrics.cm_per_360 == doctest::Approx(40.8163).epsilon(0.001));
    CHECK(metrics.inches_per_360 == doctest::Approx(16.0694).epsilon(0.001));

    const auto* cs2 = aimval::find_sens_game("cs2");
    REQUIRE(cs2);
    CHECK(aimval::convert_to_valorant_sens(1.2, cs2->yaw) == doctest::Approx(1.2 * 0.022 / 0.07));
    CHECK(aimval::convert_from_valorant_sens(0.4, cs2->yaw) == doctest::Approx(0.4 * 0.07 / 0.022));

    CHECK_FALSE(aimval::compute_sens_metrics(0.0, 800).valid);
    CHECK_FALSE(aimval::compute_sens_metrics(0.4, 0).valid);
    CHECK(aimval::convert_to_valorant_sens(-1.0, 0.022) == 0.0);
}

TEST_CASE("I18n loader resolves locale packs with English fallback and override priority")
{
    const auto scratch = fs::path(AV_TEST_SCRATCH) / "i18n-test";
    std::error_code ignored;
    fs::remove_all(scratch, ignored);
    fs::create_directories(scratch / "data" / "overrides" / "i18n");
    {
        std::ofstream out(scratch / "data" / "overrides" / "i18n" / "ko.json", std::ios::binary);
        out << R"({"Settings":"OVERRIDE_KO","{} maps":"CUSTOM_{}_MAPS"})";
    }

    const auto overridden = aimval::I18nCatalog::load(scratch / "data", "ko");
    CHECK(overridden.loaded());
    CHECK(overridden.translate("Settings") == "OVERRIDE_KO");
    CHECK(overridden.translate("5 maps") == "CUSTOM_5_MAPS");
    CHECK(overridden.translate("Missing key stays English") == "Missing key stays English");

    const auto english = aimval::I18nCatalog::load(scratch / "data", "en");
    CHECK(english.loaded());
    CHECK(english.translate("Settings") == "Settings");

    const auto source_data = fs::path(AV_TEST_SOURCE_ROOT) / "data";
    for (const auto code : {"es", "pt-BR", "ru"}) {
        CHECK(aimval::normalize_locale(code) == code);
        const auto locale = aimval::I18nCatalog::load(source_data, code);
        CHECK(locale.loaded());
        CHECK(locale.translate("Settings") != "Settings");
        CHECK(locale.translate("Calibration") != "Calibration");
        CHECK(locale.translate("Crosshair") != "Crosshair");
        CHECK(locale.translate("Unmapped English phrase 9876") == "Unmapped English phrase 9876");
    }
    const auto pt = aimval::I18nCatalog::load(source_data, "pt-BR");
    const auto ru = aimval::I18nCatalog::load(source_data, "ru");
    CHECK(pt.translate("Your rank -") != "Your rank -");
    CHECK(ru.translate("Your rank -") != "Your rank -");
    CHECK(ru.translate("Round 2 of 5") != "Round 2 of 5");
    CHECK(ru.translate("Round 2 of 5").find("2") != std::string::npos);
    CHECK(ru.translate("Round 2 of 5").find("5") != std::string::npos);

    if (fs::is_directory(AV_UPSTREAM_DIR)) {
        const auto source_data = fs::path(AV_TEST_SOURCE_ROOT) / "data";
        const auto ko = aimval::I18nCatalog::load(source_data, "ko");
        const auto ja = aimval::I18nCatalog::load(source_data, "ja");
        const auto zh = aimval::I18nCatalog::load(source_data, "zh");
        CHECK(ko.loaded());
        CHECK(ja.loaded());
        CHECK(zh.loaded());
        CHECK(ko.translate("Settings") != "Settings");
        CHECK(ja.translate("Settings") != "Settings");
        CHECK(zh.translate("Settings") != "Settings");
        CHECK(ko.translate("Unmapped English phrase 9876") == "Unmapped English phrase 9876");
    }
}

TEST_CASE("Welcome guide selects setup or current release news and localizes all five highlights")
{
    using namespace aimval;
    const auto source = fs::path(AV_TEST_SOURCE_ROOT);
    const auto news = load_welcome_news(source / "data/welcome-news.json");
    REQUIRE(news.items.size() == 5);
    const auto version = av::read_json(source / "vcpkg.json").at("version-string").get<std::string>();
    if (!version.ends_with("-dev")) CHECK(news.version == version);
    CHECK(welcome_display(true, true, news.version, "", news) == WelcomeDisplay::guide);
    CHECK(welcome_display(true, false, news.version, "", news) == WelcomeDisplay::news);
    CHECK(welcome_display(true, false, news.version, news.version, news) == WelcomeDisplay::none);
    CHECK(welcome_display(false, false, news.version, news.version, news) == WelcomeDisplay::guide);
    CHECK(welcome_display(true, true, "0.4.0-dev", "", news) == WelcomeDisplay::guide);
    CHECK(welcome_display(true, false, "0.4.0-dev", "", news) == WelcomeDisplay::none);
    CHECK(welcome_display(true, false, "", "", news) == WelcomeDisplay::none);

    for (const auto* locale : {"es", "pt-BR", "ru"}) {
        CAPTURE(locale);
        const auto catalog = av::read_json(source / "data/i18n" / (std::string(locale) + ".json"));
        for (const auto& item : news.items) CHECK(catalog.contains(item));
        for (const auto* key : {"Welcome guide", "Play online", "Get ready to play", "Back", "Next", "Skip", "Done",
                                "Training and settings", "During a match",
                                "Choose a drill in Practice and select Start training.", "Scoreboard",
                                "No VALORANT config files found.", "Settings imported.", "Previous settings restored."}) {
            CAPTURE(key);
            CHECK(catalog.contains(key));
        }
    }
}

TEST_CASE("Crosshair settings and Pro picker strings exist in every shipped locale")
{
    const auto data = fs::path(AV_TEST_SOURCE_ROOT) / "data";
    const auto maps = av::read_json(data / "maps.json").at("maps");
    constexpr std::string_view labels[]{
        "Crosshair", "Previous background", "Preview background", "Next background", "Range", "Light",
        "Dark", "Mid-gray", "Saved VALORANT crosshairs", "VALORANT settings not found.",
        "No saved crosshairs for the last-used account.",
        "Could not read the last-used account's crosshairs.", "Choose a crosshair",
        "Active in VALORANT", "Error preview", "Pro crosshairs", "Undo", "Paste a crosshair code",
        "Import code", "Copy code", "Close", "Search crosshairs", "Community", "Free agent", "In use",
        "Use", "Popular", "Pros", "No matching crosshairs.", "Primary", "ADS", "Sniper", "General",
        "Use advanced options", "Copy primary crosshair for ADS", "Use primary crosshair on shotguns",
        "Fade crosshair with firing error", "Show spectated crosshair",
        "Turn on Advanced options to preview your sniper settings.", "Center dot", "Color",
        "Custom hex", "Center dot thickness", "Center dot opacity",
        "Turn on Advanced options and turn off Copy primary crosshair to preview your ADS settings.",
        "Crosshair color", "Outlines", "Outline thickness", "Outline opacity",
        "Override firing error offset", "Show lines", "Opacity", "Line length",
        "Independent vertical length", "Vertical length", "Line thickness", "Line offset",
        "Movement error", "Movement error multiplier", "Firing error", "Firing error multiplier",
        "Inner lines", "Outer lines", "White", "Green", "Yellow green", "Green yellow", "Yellow",
        "Cyan", "Pink", "Red", "Custom", "Cancel", "On", "Off", "Crosshair restored.",
        "Crosshair code copied.", "Crosshair imported.", "Enter a valid VALORANT crosshair code.",
    };
    for (const auto code : {"es", "pt-BR", "ru"}) {
        CAPTURE(code);
        const auto catalog = av::read_json(data / "i18n" / (std::string(code) + ".json"));
        const auto check_label = [&](std::string_view label) {
            CAPTURE(label);
            CHECK_FALSE(catalog.value(std::string(label), std::string{}).empty());
        };
        for (const auto label : labels) check_label(label);
        // Text saved in the wrong encoding turns letters into question marks.
        for (const auto& [source, text] : catalog.items()) {
            if (!text.is_string()) continue;
            CAPTURE(source);
            CHECK(std::ranges::count(text.get_ref<const std::string&>(), '?') <= std::ranges::count(source, '?'));
        }
        for (const auto& map : maps) check_label(map.at("name").get<std::string>());
    }
}

TEST_CASE("Supporter gradient controls exist in the supported locales")
{
    const auto data = fs::path(AV_TEST_SOURCE_ROOT) / "data";
    constexpr std::string_view labels[]{"Name gradient", "Animate gradient", "Animate name colors",
        "Gradient speed", "Gradient width", "Direction", "Left", "Right", "Reset animation",
        "Back to chat settings", "Save gradient", "Remove gradient", "Invalid gradient animation"};
    for (const auto code : {"es", "pt-BR", "ru"}) {
        const auto catalog = av::read_json(data / "i18n" / (std::string(code) + ".json"));
        for (const auto label : labels) {
            CAPTURE(code);
            CAPTURE(label);
            CHECK_FALSE(catalog.value(std::string(label), std::string{}).empty());
        }
    }
}

TEST_CASE("VALORANT import preview computes diff and automatic backup supports one-click undo")
{
    const auto root = fs::path(AV_TEST_SCRATCH) / "import-undo-test";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    fs::create_directories(root / "account" / "Windows");
    fs::create_directories(root / "account" / "WindowsClient");
    const auto settings_path = root / "aimval" / "settings.json";
    const auto riot = root / "account" / "Windows" / "RiotUserSettings.ini";
    const auto keys = root / "account" / "WindowsClient" / "BackupKeybinds.json";

    aimval::PlayerSettings initial;
    initial.sensitivity = 0.5;
    initial.ads = 1.0;
    initial.scope = 1.0;
    initial.binds = {{"jump", {32}}, {"fire", {1}}};
    aimval::save_player_settings(settings_path, initial);

    {
        std::ofstream out(riot, std::ios::binary);
        out << "[Settings]\n"
               "EAresFloatSettingName::MouseSensitivity=0.35\n"
               "EAresFloatSettingName::MouseSensitivityADS=0.85\n";
    }
    {
        std::ofstream out(keys, std::ios::binary);
        out << R"({"actionMappings":[{"name":"Jump","key":"MouseScrollDown","bindIndex":1}]})";
    }

    const auto preview = aimval::preview_valorant_import({riot, keys}, false);
    REQUIRE(preview.changed);
    auto current = initial;
    current.ads = 0.6;
    current.scope = 1.25;
    const auto next = preview.imported.apply(current, preview.profile);
    CHECK(next.sensitivity == doctest::Approx(0.35));
    CHECK(next.ads == doctest::Approx(0.85));
    CHECK(next.scope == 1.25);
    CHECK(next.binds.at("jump") == nlohmann::json({32, 256}));
    CHECK(preview.diffs.size() >= 3);
    CHECK_FALSE(aimval::has_import_backup(settings_path));

    aimval::apply_valorant_import(settings_path, current, next);
    REQUIRE(aimval::has_import_backup(settings_path));
    const auto after_apply = aimval::load_player_settings(settings_path, initial);
    CHECK(after_apply.sensitivity == doctest::Approx(0.35));
    CHECK(after_apply.ads == doctest::Approx(0.85));

    const auto restored = aimval::undo_valorant_import(settings_path, initial);
    CHECK(restored.sensitivity == doctest::Approx(0.5));
    CHECK(restored.ads == doctest::Approx(0.6));
    CHECK(restored.scope == 1.25);
    CHECK(restored.binds.at("jump") == nlohmann::json({32}));
    CHECK_FALSE(aimval::has_import_backup(settings_path));
    const auto reloaded = aimval::load_player_settings(settings_path, initial);
    CHECK(reloaded.sensitivity == doctest::Approx(0.5));
}

TEST_CASE("Local VALORANT crosshairs follow only LastKnownUser in saved order")
{
    using aimval::LocalCrosshairStatus;
    const auto root = fs::path(AV_TEST_SCRATCH) / "local-crosshair-profiles";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    REQUIRE(aimval::read_local_crosshair_profiles(root).status == LocalCrosshairStatus::missing_config);
    const std::string first = "3875be5d-1111-2222-3333-444444444444";
    const std::string second = "aaaaaaaa-1111-2222-3333-444444444444";
    const auto write_profiles = [&](const std::string& user, std::string_view data) {
        const auto folder = root / user / "Windows";
        fs::create_directories(folder);
        std::ofstream(folder / "RiotUserSettings.ini", std::ios::binary) << data;
    };
    const auto set_user = [&](const std::string& user) {
        fs::create_directories(root / "WindowsClient");
        std::ofstream(root / "WindowsClient" / "RiotLocalMachine.ini", std::ios::binary)
            << "\xef\xbb\xbf[UserInfo]\nLastKnownUser=" << user << "\n";
    };
    const std::string first_ini = "[Settings]\nEAresStringSettingName::SavedCrosshairProfileData="
        R"({"profiles":[{"profileName":"Zulu","primary":{"bHasOutline":true,"innerLines":{"lineLength":4}}},)"
        R"({"profileName":"Alpha & Beta","primary":{"innerLines":{"lineLength":7}}}],"currentProfile":1})" "\n";
    write_profiles(first + "-na", first_ini);
    write_profiles(second + "-eu", "[Settings]\nEAresStringSettingName::SavedCrosshairProfileData="
        R"({"profiles":[{"profileName":"Gamma","primary":{"color":{"r":18,"g":201,"b":255}}}],"currentProfile":0})" "\n");
    auto result = aimval::read_local_crosshair_profiles(root);
    CHECK(result.status == LocalCrosshairStatus::unreadable);
    CHECK(result.profiles.empty());

    set_user(first);
    result = aimval::read_local_crosshair_profiles(root);
    CHECK(result.status == LocalCrosshairStatus::ready);
    REQUIRE(result.profiles.size() == 2);
    CHECK(result.profiles[0].name == "Zulu");
    CHECK_FALSE(result.profiles[0].active);
    CHECK(result.profiles[0].crosshair.at("innerLength") == 4);
    CHECK(result.profiles[1].name == "Alpha & Beta");
    CHECK(result.profiles[1].active);
    CHECK(result.profiles[1].crosshair.at("innerLength") == 7);
    {
        std::ifstream file(root / (first + "-na") / "Windows/RiotUserSettings.ini", std::ios::binary);
        CHECK(std::string(std::istreambuf_iterator<char>(file), {}) == first_ini);
    }

    const nlohmann::json original{{"ads", {{"innerLength", 5}}}, {"sniperCenterDot", false}};
    auto equipped = original;
    aimval::CrosshairUndo undo;
    CHECK(undo.apply(equipped, result.profiles[0].crosshair));
    CHECK(undo.apply(equipped, result.profiles[1].crosshair));
    CHECK_FALSE(undo.apply(equipped, result.profiles[1].crosshair));
    CHECK(undo.restore(equipped));
    CHECK(equipped == result.profiles[0].crosshair);
    CHECK_FALSE(undo.restore(equipped));
    CHECK(undo.apply(equipped, original));
    CHECK(undo.apply(equipped, result.profiles[1].crosshair));
    CHECK(undo.restore(equipped));
    CHECK(equipped == original);

    set_user(second);
    result = aimval::read_local_crosshair_profiles(root);
    REQUIRE(result.profiles.size() == 1);
    CHECK(result.profiles.front().name == "Gamma");
    CHECK(result.profiles.front().active);
    CHECK(result.profiles.front().crosshair.at("color") == "#12c9ff");

    write_profiles(second + "-eu", "[Settings]\nEAresStringSettingName::SavedCrosshairProfileData="
        R"({"profiles":[],"currentProfile":-1})" "\n");
    CHECK(aimval::read_local_crosshair_profiles(root).status == LocalCrosshairStatus::no_profiles);
    write_profiles(second + "-eu", "[Settings]\nEAresStringSettingName::SavedCrosshairProfileData=bad\n");
    result = aimval::read_local_crosshair_profiles(root);
    CHECK(result.status == LocalCrosshairStatus::unreadable);
    CHECK(result.profiles.empty());
    fs::remove(root / (second + "-eu") / "Windows/RiotUserSettings.ini");
    result = aimval::read_local_crosshair_profiles(root);
    CHECK(result.status == LocalCrosshairStatus::unreadable);
    CHECK(result.profiles.empty());
}

TEST_CASE("Collection catalog includes registry skins, melee, agents and UI prefs persist")
{
    const auto source_data = fs::path(AV_TEST_SOURCE_ROOT) / "data";
    const auto catalog = aimval::CollectionCatalog::load(source_data);
    const auto* vandal = catalog.find_weapon("vandal");
    const auto* melee = catalog.find_weapon("melee");
    REQUIRE(vandal);
    REQUIRE(melee);
    CHECK_FALSE(std::ranges::any_of(vandal->skins, [](const aimval::SkinItem& s) {
        return s.id == "prelude-vandal";
    }));
    CHECK(catalog.agents.size() == 7);
    for (const char* id : {"jett", "neon", "chamber", "reyna", "iso", "raze", "hush"}) {
        CHECK(catalog.find_agent(id) != nullptr);
    }
    const auto* hush_agent = catalog.find_agent("hush");
    REQUIRE(hush_agent);
    CHECK(hush_agent->name == "Hush");
    CHECK(hush_agent->role == "Duelist");
    REQUIRE(hush_agent->kit.size() == 4);
    CHECK(hush_agent->kit[0].label == "Flow");
    CHECK(hush_agent->kit[1].label == "Flashbulb");
    CHECK(hush_agent->kit[2].label == "Displacement");
    CHECK(hush_agent->kit[3].label == "Suspension");

    const bool has_prelude_standard = std::ranges::any_of(
        vandal->skins, [](const aimval::SkinItem& s) {
            return s.id == "prelude-chaos-vandal-standard" && s.local_vfx;
        });
    const bool has_prelude_blue = std::ranges::any_of(
        vandal->skins, [](const aimval::SkinItem& s) { return s.id == "prelude-chaos-vandal-blue"; });
    // Registry skins are hidden when the local viewmodel packs are absent, so the
    // per-skin checks only apply on a checkout with the gitignored content folder.
    if (fs::is_directory(fs::path(AV_TEST_SOURCE_ROOT) / "content/viewmodels")) {
        CHECK(has_prelude_standard);
        CHECK(has_prelude_blue);
        CHECK(melee->skins.size() >= 5);
        CHECK(std::ranges::any_of(
            melee->skins, [](const aimval::SkinItem& s) { return s.id == "naru-kami"; }));
    } else {
        MESSAGE("Prelude and melee skin checks require the local content folder");
    }

    const auto prefs_path = aimval::ui_preferences_path(
        fs::path(AV_TEST_SCRATCH) / "prefs-test" / "settings.json");
    std::error_code ignored;
    fs::remove(prefs_path, ignored);
    aimval::UiPreferences prefs;
    prefs.language = "ko";
    prefs.sfx_volume = 0.65f;
    prefs.agent = "chamber";
    prefs.equip_skin("vandal", "prelude-chaos-vandal-green");
    prefs.equip_skin("melee", "kuronami");
    prefs.crosshair_background = "ascent";
    aimval::save_ui_preferences(prefs_path, prefs);

    const auto loaded = aimval::load_ui_preferences(prefs_path);
    CHECK(loaded.crosshair_background == "ascent");
    CHECK(loaded.language == "ko");
    CHECK(loaded.sfx_volume == doctest::Approx(0.65f));
    CHECK(loaded.agent == "chamber");
    CHECK(loaded.equipped_skin("vandal") == "prelude-chaos-vandal-green");
    CHECK(loaded.equipped_skin("melee") == "kuronami");
}

TEST_CASE("In-match agent selections survive a UI preferences reload")
{
    const auto prefs_path = aimval::ui_preferences_path(
        fs::path(AV_TEST_SCRATCH) / "prefs-agents" / "settings.json");
    std::error_code ignored;
    fs::remove(prefs_path, ignored);
    for (const std::string agent : {"jett", "neon", "chamber", "reyna", "iso", "raze", "hush"}) {
        aimval::UiPreferences prefs;
        prefs.agent = agent;
        aimval::save_ui_preferences(prefs_path, prefs);
        const auto loaded = aimval::load_ui_preferences(prefs_path);
        CHECK(loaded.agent == agent);
    }
}

TEST_CASE("Buddy selections persist and discard malformed entries")
{
    const auto path = aimval::ui_preferences_path(
        fs::path(AV_TEST_SCRATCH) / "prefs-buddies" / "settings.json");
    aimval::UiPreferences prefs;
    prefs.language = "ko";
    prefs.equip_skin("vandal", "example");
    av::workshop::WorkshopSession first{"private-token", "Player", "expiry", "123456789012345678", {{"immortal", 1, 1}}};
    av::workshop::WorkshopSession second{"other-token", "Player", "expiry", "987654321098765432", {{"radiant", 1, 1}}};
    REQUIRE(av::workshop::equip_buddy(first, prefs.buddy_selections, "vandal", "immortal", false));
    REQUIRE(av::workshop::equip_buddy(second, prefs.buddy_selections, "phantom", "radiant", false));
    prefs.buddy_selections["123456789012345678"]["ghost"] = "none";
    const av::workshop::WorkshopSession guest;
    REQUIRE(av::workshop::equip_buddy(guest, prefs.buddy_selections, "vandal", "aimval", false));
    prefs.buddy_selections["guest"]["phantom"] = "riot-fist";
    aimval::save_ui_preferences(path, prefs);
    auto loaded = aimval::load_ui_preferences(path);
    CHECK(loaded.language == "ko");
    CHECK(loaded.equipped_skin("vandal") == "example");
    CHECK(av::workshop::equipped_buddy(first, loaded.buddy_selections, "vandal") == "immortal");
    CHECK(av::workshop::equipped_buddy(guest, loaded.buddy_selections, "vandal") == "aimval");
    CHECK(av::workshop::equipped_buddy(guest, loaded.buddy_selections, "phantom") == "none");
    CHECK(av::workshop::equipped_buddy(second, loaded.buddy_selections, "vandal") == "none");
    CHECK(av::workshop::equipped_buddy(second, loaded.buddy_selections, "phantom") == "radiant");
    first.buddies.clear();
    CHECK(av::workshop::equipped_buddy(first, loaded.buddy_selections, "vandal") == "none");
    std::ifstream saved(path);
    const std::string contents((std::istreambuf_iterator<char>(saved)), {});
    CHECK(contents.find("123456789012345678") == std::string::npos);
    CHECK(contents.find("987654321098765432") == std::string::npos);
    CHECK(contents.find("token") == std::string::npos);
}

TEST_CASE("Auto restart preferences default off and survive reload")
{
    const auto path = aimval::ui_preferences_path(
        fs::path(AV_TEST_SCRATCH) / "prefs-auto-restart" / "settings.json");
    std::error_code ignored;
    fs::remove(path, ignored);
    auto prefs = aimval::load_ui_preferences(path);
    CHECK_FALSE(prefs.auto_restart_on_death);
    CHECK_FALSE(prefs.auto_restart_on_win);
    prefs.auto_restart_on_death = true;
    prefs.auto_restart_on_win = true;
    aimval::save_ui_preferences(path, prefs);
    const auto loaded = aimval::load_ui_preferences(path);
    CHECK(loaded.auto_restart_on_death);
    CHECK(loaded.auto_restart_on_win);
}

TEST_CASE("Auto restart eligibility follows outcome and preferences")
{
    aimval::UiPreferences prefs;
    CHECK_FALSE(prefs.should_auto_restart(true, false, true));
    CHECK_FALSE(prefs.should_auto_restart(true, false, false));
    prefs.auto_restart_on_death = true;
    CHECK(prefs.should_auto_restart(true, false, true));
    CHECK_FALSE(prefs.should_auto_restart(true, false, false));
    prefs.auto_restart_on_death = false;
    prefs.auto_restart_on_win = true;
    CHECK_FALSE(prefs.should_auto_restart(true, false, true));
    CHECK(prefs.should_auto_restart(true, false, false));
    prefs.auto_restart_on_death = true;
    for (bool died : {false, true}) {
        CHECK(prefs.should_auto_restart(true, false, died));
        CHECK_FALSE(prefs.should_auto_restart(false, false, died));
        CHECK_FALSE(prefs.should_auto_restart(true, true, died));
    }
}

TEST_CASE("Collection preview resolves the installed registry")
{
    const auto root = fs::path(AV_TEST_SOURCE_ROOT);
    const auto data = root / "data";
    if (aimval::collection_model_pack(data, "vandal", "default-vandal").empty()) {
        MESSAGE("Collection asset check requires installed viewmodel packs");
        return;
    }
    const auto catalog = aimval::CollectionCatalog::load(data);
    for (const auto& group : av::sim::buy_groups())
        for (const auto id : group.items)
            if (av::sim::buy_is_gun(id)) CHECK(catalog.find_weapon(id));
    for (const auto& weapon : catalog.weapons) {
        CAPTURE(weapon.id);
        for (const auto& skin : weapon.skins) {
            CAPTURE(skin.id);
            const auto& path = skin.preview_pack;
            CHECK(path == aimval::collection_model_pack(data, weapon.id, skin.id));
            if (!skin.picture_reason().empty()) {
                CHECK(skin.picture_reason() == "Viewmodel pack is not installed");
                CHECK_FALSE(skin.image_asset.empty());
                continue;
            }
            CHECK_FALSE(path.empty());
            if (path.empty()) continue;
            const auto pack = av::assets::read_pack(path);
            const auto stem = "aim-viewmodel/" + path.stem().string();
            CHECK(std::ranges::find(pack.blobs, stem + ".json", &av::assets::PackedBlob::name) != pack.blobs.end());
            CHECK(std::ranges::find(pack.blobs, stem + ".bin", &av::assets::PackedBlob::name) != pack.blobs.end());
        }
    }
    const auto registry = av::read_json(data / "skins/registry.json");
    for (const auto& entry : registry.at("skins")) {
        const auto id = entry.at("weapon").get<std::string>();
        const auto* weapon = catalog.find_weapon(id);
        for (const auto& variant : entry.at("variants")) {
            aimval::SkinItem authored;
            authored.id = variant.at("id").get<std::string>();
            CAPTURE(authored.id);
            authored.preview_pack = aimval::collection_model_pack(data, id, authored.id);
            if (authored.preview_pack.empty()) {
                CHECK(authored.picture_reason() == "Viewmodel pack is not installed");
            } else {
                REQUIRE(weapon);
                const auto found = std::ranges::find_if(weapon->skins,
                    [&](const auto& item) { return item.matches(authored.id); });
                REQUIRE(found != weapon->skins.end());
                CHECK(found->preview_pack == authored.preview_pack);
                CHECK(std::ranges::count(weapon->skins, authored.id, &aimval::SkinItem::id) == 1);
                if (const auto alias = variant.value("collection_alias", ""); !alias.empty()) {
                    CAPTURE(alias);
                    CHECK(found->matches(alias));
                    CHECK(std::ranges::count_if(weapon->skins,
                        [&](const auto& item) { return item.matches(alias); }) == 1);
                }
            }
        }
    }
}

TEST_CASE("Collection preview drag, zoom and reset enforce the viewer limits")
{
    const auto panel = aimval::collection_preview_extent(1150, 890, 2);
    CHECK(panel.width == 2300);
    CHECK(panel.height == 1780);
    const auto large = aimval::collection_preview_extent(3840, 2160, 2);
    CHECK(large.width <= 4096);
    CHECK(large.width * large.height <= 8 * 1024 * 1024);
    aimval::CollectionPreviewMotion motion;
    motion.default_fov = 30;
    motion.min_fov = 15;
    motion.max_fov = 45;
    motion.reset();
    motion.press(0, 20, 20);
    motion.move(200, -200, 300, 300);
    motion.tick(.125f);
    CHECK(motion.yaw == -40);
    CHECK(motion.roll == 40);
    motion.release();
    motion.tick(.25f);
    CHECK(motion.yaw == 0);
    CHECK(motion.roll == 0);
    motion.zoom(20);
    motion.tick(1.f / 6);
    CHECK(motion.fov == 22.5f);
    motion.press(1, 0, 0);
    motion.move(500, 100, 200, 200);
    motion.tick(1);
    CHECK(motion.pan == 1);
    CHECK(motion.fov == 15);
    motion.zoom(-20);
    motion.tick(1);
    CHECK(motion.pan == 0);
    CHECK(motion.fov == 45);
    motion.reset();
    CHECK(motion.fov == 30);
    CHECK(motion.button == -1);
}

TEST_CASE("Collection catalog hides registry skins whose local pack is missing")
{
    const auto temp_root = fs::path(AV_TEST_SCRATCH) / "collection-missing-pack";
    std::error_code ignored;
    fs::remove_all(temp_root, ignored);
    const auto data_dir = temp_root / "data";
    fs::create_directories(data_dir / "skins");
    fs::create_directories(temp_root / "content" / "viewmodels");
    // A release test run can inherit AIMVAL_PACK_ROOT for real installed packs.
    // The catalog honors that override; keep our synthetic packs isolated and
    // restore the caller's environment even when a REQUIRE aborts the test.
    struct RestorePackRoot {
        const std::wstring previous = _wgetenv(L"AIMVAL_PACK_ROOT")
            ? _wgetenv(L"AIMVAL_PACK_ROOT") : L"";
        ~RestorePackRoot() { _wputenv_s(L"AIMVAL_PACK_ROOT", previous.c_str()); }
    } restore_pack_root;
    REQUIRE(_wputenv_s(L"AIMVAL_PACK_ROOT",
                       fs::absolute(temp_root / "content").c_str()) == 0);
    std::ofstream(temp_root / "content" / "viewmodels" / "recon-phantom-standard.pack") << "full";
    CHECK(aimval::collection_model_pack(data_dir, "phantom", "../viewmodels/recon-phantom-standard").empty());
    std::ofstream(temp_root / "content" / "viewmodels" / "gaia-s-vengeance-vandal-standard.pack") << "full";
    std::ofstream(temp_root / "content" / "viewmodels" / "missing-skin.pack") << "family";
    std::ofstream(temp_root / "content" / "viewmodels" / "missing-skin-blue.pack") << "variant";
    std::ofstream(data_dir / "skins" / "registry.json") << R"({
        "skins": [{
            "family": "missing-skin",
            "weapon": "vandal",
            "name": "Missing Skin",
            "variants": [
                {"id": "missing-skin-standard", "label": "Standard", "swatch": "#ffffff"},
                {"id": "missing-skin-blue", "label": "Blue", "swatch": "#2f7bff"}
            ]
        }, {
            "family": "recon-phantom",
            "weapon": "phantom",
            "name": "Recon Phantom",
            "variants": [
                {"id": "recon-phantom-standard", "label": "Standard", "collection_alias": "recon-phantom"}
            ]
        }, {
            "family": "gaia-s-vengeance-vandal",
            "weapon": "vandal",
            "name": "Gaia's Vengeance Vandal",
            "variants": [
                {"id": "gaia-s-vengeance-vandal-standard", "label": "Standard"}
            ]
        }, {
            "family": "paper-classic",
            "weapon": "classic",
            "name": "Paper Classic",
            "variants": [{"id": "paper-classic-blue", "label": "Blue"}]
        }, {
            "family": "paper-bandit",
            "weapon": "bandit",
            "name": "Paper Bandit",
            "variants": [
                {"id": "paper-bandit-standard", "label": "Standard"},
                {"id": "paper-bandit-blue", "label": "Blue"}
            ]
        }]
    })";
    const auto catalog = aimval::CollectionCatalog::load(data_dir);
    const auto* vandal = catalog.find_weapon("vandal");
    REQUIRE(vandal);
    const auto gaia = std::ranges::find(vandal->skins, "gaia-vandal-blue", &aimval::SkinItem::id);
    REQUIRE(gaia != vandal->skins.end());
    CHECK(gaia->family == "gaia-s-vengeance-vandal");
    CHECK(gaia->variant == "Blue");
    CHECK_FALSE(std::ranges::any_of(
        vandal->skins, [](const aimval::SkinItem& s) { return s.id == "missing-skin-standard"; }));
    CHECK(std::ranges::any_of(
        vandal->skins, [](const aimval::SkinItem& s) { return s.id == "missing-skin-blue"; }));
    const auto* phantom = catalog.find_weapon("phantom");
    REQUIRE(phantom);
    const auto recon = std::ranges::find(phantom->skins, "recon-phantom-standard", &aimval::SkinItem::id);
    REQUIRE(recon != phantom->skins.end());
    CHECK(recon->matches("recon-phantom"));
    CHECK(recon->matches("recon-phantom-standard"));
    CHECK_FALSE(recon->matches("recon-phantom-red"));
    CHECK(std::ranges::find(phantom->skins, "recon-phantom", &aimval::SkinItem::id) == phantom->skins.end());
    const auto red = std::ranges::find(phantom->skins, "recon-phantom-red", &aimval::SkinItem::id);
    REQUIRE(red != phantom->skins.end());
    CHECK(red->family == recon->family);
    CHECK_FALSE(catalog.find_weapon("bandit"));
    CHECK_FALSE(catalog.find_weapon("classic"));
    std::ofstream(temp_root / "content" / "viewmodels" / "paper-classic-blue.pack") << "variant";
    CHECK(aimval::UiPreferences{}.equipped_skin("bandit") == "default");

    std::ofstream(temp_root / "content" / "viewmodels" / "paper-bandit-blue.pack") << "variant";
    const auto installed = aimval::CollectionCatalog::load(data_dir);
    const auto* classic = installed.find_weapon("classic");
    REQUIRE(classic);
    REQUIRE(classic->skins.size() == 2);
    CHECK(classic->skins[0].id == "default");
    CHECK(classic->skins[1].id == "paper-classic-blue");
    const auto* bandit = installed.find_weapon("bandit");
    REQUIRE(bandit);
    CHECK(bandit->label == "Bandit");
    REQUIRE(bandit->skins.size() == 2);
    CHECK(bandit->skins[0].id == "default");
    CHECK(bandit->skins[1].id == "paper-bandit-blue");
    CHECK(bandit->skins[1].has_pack);

    const auto prefs_path = temp_root / "settings.ui.json";
    aimval::UiPreferences prefs;
    prefs.equip_skin("bandit", bandit->skins[1].id);
    aimval::save_ui_preferences(prefs_path, prefs);
    CHECK(aimval::load_ui_preferences(prefs_path).equipped_skin("bandit") == "paper-bandit-blue");
    fs::remove_all(temp_root, ignored);
}

TEST_CASE("RmlUi loads Settings, Collection and Agent Picker documents and renders CJK text")
{
    auto rt = make_target(1280, 720);
    const auto data = stage_screens_data("rml-screens2");
    av::RmlContext ui(rt.device.Get(), rt.gpu.Get(), data);

    const auto verify_doc = [&](const char* path, std::initializer_list<const char*> ids) {
        auto* doc = ui.context().LoadDocument(path);
        REQUIRE(doc);
        doc->Show();
        ui.render(1280, 720);
        for (const char* id : ids) {
            INFO(path, " ", id);
            auto* el = doc->GetElementById(id);
            REQUIRE(el);
        }
        doc->Close();
    };

    verify_doc("ui/screens/settings.rml", {"settings-title", "st-tabs", "st-body", "nav-back"});
    verify_doc("ui/screens/pause.rml", {"btn-change-skin"});
    verify_doc("ui/screens/match_overlay.rml", {"btn-overlay-resume", "btn-overlay-collection"});
    verify_doc("ui/screens/collection.rml",
               {"col-title", "col-preview", "col-info", "collection-weapon", "col-tiles", "col-inspect"});
    verify_doc("ui/screens/agent_picker.rml", {"ap-title", "ap-close", "ap-confirm", "ap-list", "ap-preview-art", "ap-preview-name"});
    {
        auto* picker = ui.context().LoadDocument("ui/screens/agent_picker.rml");
        REQUIRE(picker);
        picker->Show();
        ui.render(1280, 720);
        const auto enhanced_bg = picker->GetProperty<Rml::Colourb>("background-color");
        CHECK(enhanced_bg.alpha < 255);
        picker->SetClass("es-ui-performance", true);
        ui.render(1280, 720);
        const auto perf_bg = picker->GetProperty<Rml::Colourb>("background-color");
        CHECK(perf_bg.alpha == 255);
        auto* roster = picker->GetElementById("ap-list");
        auto* preview = picker->GetElementById("ap-preview-art");
        REQUIRE(roster);
        REQUIRE(preview);
        std::string cards;
        for (int i = 0; i < 31; ++i) {
            cards += "<button class='ap-card es-control'><img class='ap-face' "
                     "src='/ui/hud/portraits/hush.png'/><span class='ap-name'>"
                     "Long translated name</span></button>";
        }
        roster->SetInnerRML(cards);
        preview->SetInnerRML("<img class='ap-face' src='/ui/hud/portraits/hush.png'/>");
        for (const auto [width, height] : {std::pair{1280, 720}, {1920, 1080}, {2560, 1440}, {1280, 960}}) {
            INFO(width, " x ", height);
            ui.render(width, height);
            auto* first = roster->GetChild(0);
            auto* last = roster->GetChild(30);
            REQUIRE(first);
            REQUIRE(last);
            const auto top = [](Rml::Element* element) {
                return element->GetAbsoluteOffset(Rml::BoxArea::Border).y;
            };
            CHECK(top(last) > top(first));
            CHECK(top(last) + last->GetOffsetHeight() <= top(picker->GetElementById("ap-confirm")));
            CHECK(first->GetOffsetWidth() == doctest::Approx(last->GetOffsetWidth()));
            CHECK(first->GetChild(0)->GetOffsetWidth() == doctest::Approx(first->GetChild(0)->GetOffsetHeight()));
            CHECK(top(first->GetChild(1)) + first->GetChild(1)->GetOffsetHeight() <= top(first) + first->GetOffsetHeight());
            CHECK(preview->GetChild(0)->GetOffsetWidth() > 2 * first->GetChild(0)->GetOffsetWidth());
        }
        auto& context = ui.context();
        auto* first = roster->GetChild(0);
        first->Focus(true);
        context.ProcessKeyDown(Rml::Input::KI_TAB, 0);
        ui.render(1280, 720);
        CHECK(context.GetFocusElement() == roster->GetChild(1));
        CHECK(roster->GetChild(1)->IsPseudoClassSet("focus-visible"));
        auto* scroll = roster->GetParentNode();
        scroll->SetProperty("max-width", "240px");
        ui.render(1280, 720);
        REQUIRE(scroll->GetScrollHeight() > scroll->GetClientHeight());
        const auto origin = scroll->GetAbsoluteOffset(Rml::BoxArea::Content);
        context.ProcessMouseMove(int(origin.x) + 20, int(origin.y) + 20, 0);
        context.SetDefaultScrollBehavior(Rml::ScrollBehavior::Instant, 1.f);
        context.ProcessMouseWheel(Rml::Vector2f(0, 1), 0);
        ui.render(1280, 720);
        CHECK(scroll->GetScrollTop() > 0);
        context.SetDefaultScrollBehavior(Rml::ScrollBehavior::Smooth, 1.f);
        picker->Close();
    }
    verify_doc("ui/screens/lobby.rml", {"title-brand", "nav-collection", "nav-settings",
                                        "ml-fan-list", "ml-detail-photo",
                                        "ml-stats-scrim", "panel-browse-servers"});
    verify_doc("ui/screens/pause.rml", {"pause-title", "btn-agent", "btn-settings"});
    verify_doc("ui/screens/match_overlay.rml",
               {"match-overlay-title", "btn-overlay-resume", "btn-overlay-settings",
                "btn-overlay-leave", "overlay-map-controls", "overlay-map", "btn-overlay-map",
                "btn-host-map", "host-map-picker", "host-map-list", "btn-host-map-cancel"});
    verify_doc("ui/screens/buy_menu.rml", {"buy-stage"});
    {
        auto* online = ui.context().LoadDocument("ui/screens/online.rml");
        REQUIRE(online);
        online->Show();
        ui.context().Update();
        auto* mode = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(online->GetElementById("room-mode"));
        auto* format = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(online->GetElementById("room-format"));
        REQUIRE(mode);
        REQUIRE(format);
        CHECK(mode->GetValue() == "duels");
        CHECK(format->GetValue() == "lobby");
        auto* host = online->GetElementById("room-host");
        auto* weapon_field = online->GetElementById("room-weapon-field");
        REQUIRE(host);
        REQUIRE(weapon_field);
        for (const auto width : {1280, 1920, 2560}) {
            weapon_field->SetClass("hidden", false);
            ui.render(width, width * 9 / 16);
            const auto mode_box = mode->GetBox().GetSize(Rml::BoxArea::Border);
            const auto format_box = format->GetBox().GetSize(Rml::BoxArea::Border);
            CHECK(mode_box.x < 200.f);
            CHECK(mode_box == format_box);
            CHECK(mode->GetAbsoluteOffset(Rml::BoxArea::Border).y ==
                  format->GetAbsoluteOffset(Rml::BoxArea::Border).y);
            const auto host_y = host->GetAbsoluteOffset(Rml::BoxArea::Border).y;
            weapon_field->SetClass("hidden", true);
            ui.render(width, width * 9 / 16);
            CHECK(host->GetAbsoluteOffset(Rml::BoxArea::Border).y == host_y);
        }
        const auto check_choice = [&](const char* id, const char* value) {
            auto* select = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(online->GetElementById(id));
            REQUIRE(select);
            select->SetValue(value);
            CHECK(select->GetValue() == value);
            CHECK(select->GetSelection() >= 0);
        };
        check_choice("room-mode", "duels");
        check_choice("room-mode", "deathmatch");
        check_choice("room-mode", "solo");
        check_choice("room-format", "lobby");
        check_choice("room-format", "open");
        CHECK(online->QuerySelector("#room-nae[action='room-location']"));
        CHECK(online->QuerySelector("#room-pc[action='room-location']"));
        CHECK(online->QuerySelector("[action='host-room']"));
        CHECK(online->QuerySelector("[action='online-home']"));
        online->Close();
    }
    {
        auto* overlay = ui.context().LoadDocument("ui/screens/match_overlay.rml");
        REQUIRE(overlay);
        overlay->Show();
        ui.render(1280, 720);
        auto* resume = overlay->GetElementById("btn-overlay-resume");
        auto* settings = overlay->GetElementById("btn-overlay-settings");
        auto* leave = overlay->GetElementById("btn-overlay-leave");
        auto* switch_map = overlay->GetElementById("btn-overlay-map");
        auto* spectate = overlay->GetElementById("btn-overlay-spectate");
        REQUIRE(spectate);
        CHECK(spectate->GetAttribute<Rml::String>("action", {}) == "overlay-spectate");
        CHECK(spectate->GetBox().GetSize(Rml::BoxArea::Border).y == 0.f);
        REQUIRE(resume);
        REQUIRE(settings);
        REQUIRE(leave);
        REQUIRE(switch_map);
        CHECK(resume->GetAttribute<Rml::String>("action", {}) == "overlay-resume");
        CHECK(settings->GetAttribute<Rml::String>("action", {}) == "overlay-settings");
        CHECK(leave->GetAttribute<Rml::String>("action", {}) == "overlay-leave");
        CHECK(switch_map->GetAttribute<Rml::String>("action", {}) == "overlay-map");
        CHECK(switch_map->GetInnerRML() == "Switch map");
        auto* host_map = overlay->GetElementById("btn-host-map");
        auto* host_picker = overlay->GetElementById("host-map-picker");
        auto* cancel = overlay->GetElementById("btn-host-map-cancel");
        REQUIRE(host_map);
        REQUIRE(host_picker);
        REQUIRE(cancel);
        CHECK(host_map->GetInnerRML() == "Change map");
        CHECK(host_map->GetAttribute<Rml::String>("action", {}) == "host-map-open");
        CHECK(host_picker->IsClassSet("hidden"));
        CHECK(cancel->GetAttribute<Rml::String>("action", {}) == "host-map-cancel");
        const auto height = resume->GetBox().GetSize(Rml::BoxArea::Border).y;
        CHECK(settings->GetBox().GetSize(Rml::BoxArea::Border).y == height);
        CHECK(leave->GetBox().GetSize(Rml::BoxArea::Border).y == height);
        auto* actions = overlay->GetElementById("overlay-main");
        REQUIRE(actions);
        spectate->SetProperty("display", "inline-block");
        ui.render(1280, 720);
        CHECK(spectate->GetBox().GetSize(Rml::BoxArea::Border).y == height);
        CHECK(leave->GetAbsoluteOffset(Rml::BoxArea::Border).y >
              resume->GetAbsoluteOffset(Rml::BoxArea::Border).y);
        auto* map = overlay->GetElementById("overlay-map");
        REQUIRE(map);
        CHECK(switch_map->GetAbsoluteOffset(Rml::BoxArea::Border).y >
              map->GetAbsoluteOffset(Rml::BoxArea::Border).y);
        overlay->Close();
    }
    verify_doc("ui/screens/duel_summary.rml",
               {"summary-title", "summary-score", "summary-scenes", "summary-rounds",
                "summary-leave"});
    verify_doc("ui/screens/creator.rml",
               {"creator-title", "creator-map", "creator-status", "creator-props", "creator-runs"});

    // Creator status text is for failures only, so an empty status must take no
    // row. The screen hides it when there is nothing to say.
    {
        auto* creator = ui.context().LoadDocument("ui/screens/creator.rml");
        REQUIRE(creator);
        creator->Show();
        ui.render(1280, 720);
        auto* status = creator->GetElementById("creator-status");
        REQUIRE(status);
        status->SetInnerRML("Export failed: no bots");
        creator->UpdateDocument();
        CHECK(status->IsVisible());
        status->SetClass("is-hidden", true);
        creator->UpdateDocument();
        CHECK_FALSE(status->IsVisible());
        status->SetClass("is-hidden", false);
        creator->UpdateDocument();
        CHECK(status->IsVisible());
        creator->Close();
    }

    const auto default_rects = av::crosshair_rects(nlohmann::json::object(), {});
    CHECK(default_rects.size() >= 4);
    nlohmann::json sniper_cfg = {{"advancedOptions", true}, {"sniperCenterDot", true},
                               {"sniperDotThickness", 2.0f}, {"sniperDotOpacity", 0.8f}};
    av::CrosshairInput sniper_in;
    sniper_in.scope = 1.0f;
    CHECK(av::crosshair_rects(sniper_cfg, sniper_in).size() == 1);

    auto* cjk = ui.context().LoadDocumentFromMemory(R"(
        <rml><head><link type="text/rcss" href="/ui/theme.rcss"/></head>
        <body class="es-bg es-text es-head" style="display:block;width:100%;height:100%;">
        <div id="cjk" style="padding:20px;font-size:24px;">설정 / 設定 / 设置</div>
        </body></rml>
    )");
    REQUIRE(cjk);
    cjk->Show();
    ui.render(1280, 720);
    REQUIRE(cjk->GetElementById("cjk"));
    CHECK(cjk->GetElementById("cjk")->GetClientWidth() > 0);
    cjk->Close();

    // Verify RmlUi input fires capture-phase blur when clicking empty space and
    // change(linebreak=true) on Enter.
    struct InputEvents final : Rml::EventListener {
        void ProcessEvent(Rml::Event& event) override
        {
            if (event.GetId() == Rml::EventId::Blur &&
                event.GetTargetElement() && event.GetTargetElement()->GetId() == "edit-box") {
                ++blurs;
            } else if (event.GetId() == Rml::EventId::Change &&
                       event.GetTargetElement() &&
                       event.GetTargetElement()->GetId() == "edit-box") {
                if (event.GetParameter<bool>("linebreak", false)) {
                    ++linebreaks;
                }
            }
        }
        int blurs{};
        int linebreaks{};
    } input_events;
    auto* input_doc = ui.context().LoadDocumentFromMemory(R"(
        <rml><head><link type="text/rcss" href="/ui/theme.rcss"/></head>
        <body class="es-bg" style="display:block;width:100%;height:100%;">
        <input id="edit-box" type="text" value="0.40" style="width:120px;height:32px;"/>
        <div id="empty-space" style="width:400px;height:400px;"></div>
        </body></rml>
    )");
    REQUIRE(input_doc);
    input_doc->AddEventListener("blur", &input_events, true);
    input_doc->AddEventListener("change", &input_events);
    input_doc->Show();
    ui.render(1280, 720);
    auto* box = input_doc->GetElementById("edit-box");
    REQUIRE(box);
    box->Focus();
    ui.process_message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    ui.process_message(nullptr, WM_KEYUP, VK_RETURN, 0);
    CHECK(input_events.linebreaks == 1);
    const LPARAM empty_pt = MAKELPARAM(200, 200);
    ui.process_message(nullptr, WM_MOUSEMOVE, 0, empty_pt);
    ui.process_message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, empty_pt);
    ui.process_message(nullptr, WM_LBUTTONUP, 0, empty_pt);
    CHECK(input_events.blurs == 1);
    input_doc->Close();
}

TEST_CASE("combat_report_fixture")
{
    const auto report = aimval::combat_report_fixture();
    CHECK(report.active);
    CHECK(report.killer_player_name == "AcePlayer");
    CHECK(report.killer_agent_id == "vulcan");
    CHECK(report.killer_agent_name == "Vulcan");
    CHECK(report.killer_weapon_id == "vandal");
    CHECK(report.killer_weapon_name == "Vandal");
    CHECK(report.killer_health == 64);
    CHECK(report.killer_armor == 25);
    REQUIRE(report.opponents.size() == 1);
    const auto& opp = report.opponents[0];
    CHECK(opp.is_killer);
    CHECK(opp.agent_color == 0);
    CHECK(report.killer_agent_color == 0);
    CHECK(opp.damage_dealt == 120);
    CHECK(opp.damage_taken == 160);
    CHECK(opp.hits_dealt.total_hits() == 3);
    CHECK(opp.hits_taken.total_hits() == 1);
    CHECK(aimval::agent_portrait_texture("kayo", 3) == "/ui/hud/portraits/kayo.png");
    CHECK(aimval::agent_portrait_texture("grenadier") == "/ui/hud/portraits/kayo.png");
    CHECK(aimval::agent_portrait_texture("bot") == "/ui/hud/portraits/bot.png");
    CHECK(aimval::agent_portrait_texture("unknown").empty());
    CHECK(aimval::combat_report_weapon_texture("vandal") == "/ui/hud/combat_report/weapon_vandal.png");
    CHECK(aimval::combat_report_weapon_texture("unknown").empty());
}

TEST_CASE("combat report maps phantom and warden to distinct weapon art")
{
    CHECK(aimval::combat_report_weapon_texture("phantom") == "/ui/hud/weapons/phantom.png");
    CHECK(aimval::combat_report_weapon_texture("warden") == "/ui/hud/weapons/warden.png");
    CHECK(aimval::combat_report_weapon_texture("phantom") !=
          aimval::combat_report_weapon_texture("warden"));
    CHECK(aimval::combat_report_weapon_texture("phantom").find("combat_report/weapon_phantom") ==
          std::string::npos);
}

TEST_CASE("buy menu chamber weapons resolve to ability icons")
{
    const auto shared_exists = [](std::string_view path) { return path.starts_with("ui/"); };
    CHECK(aimval::equipment_icon_asset("headhunter") == "ui/hud/abilities/chamber_q.png");
    CHECK(aimval::equipment_icon_asset("tourdeforce") == "ui/hud/abilities/chamber_x.png");
    CHECK(aimval::resolve_equipment_icon("headhunter", shared_exists) ==
          "ui/hud/abilities/chamber_q.png");
    CHECK(aimval::resolve_equipment_icon("tourdeforce", shared_exists) ==
          "ui/hud/abilities/chamber_x.png");
    const auto* assets = std::getenv("AIMVAL_ASSETS");
    if (assets && *assets) {
        CHECK(fs::is_regular_file(fs::path(assets) / "ui/hud/abilities/chamber_q.png"));
        CHECK(fs::is_regular_file(fs::path(assets) / "ui/hud/abilities/chamber_x.png"));
    }
}

TEST_CASE("buy menu shields resolve to the HUD shield icon")
{
    const auto shared_exists = [](std::string_view path) { return path.starts_with("ui/"); };
    for (const std::string_view id : {"light", "regen", "heavy"}) {
        CAPTURE(id);
        CHECK(aimval::equipment_icon_asset(id) == "ui/hud/frames/armor_icon.png");
        CHECK(aimval::resolve_equipment_icon(id, shared_exists) ==
              "ui/hud/frames/armor_icon.png");
    }
    const auto* assets = std::getenv("AIMVAL_ASSETS");
    if (assets && *assets) {
        CHECK(fs::is_regular_file(fs::path(assets) / "ui/hud/frames/armor_icon.png"));
    }
}

TEST_CASE("buy menu items and agent weapon silhouettes have assets")
{
    const auto* assets = std::getenv("AIMVAL_ASSETS");
    const auto has_asset = [&](std::string_view path) {
        return path.starts_with("ui/");
    };
    for (const auto& group : av::sim::buy_groups()) {
        for (const auto item : group.items) {
            const std::string id(item);
            const auto icon = aimval::resolve_equipment_icon(id, has_asset);
            CAPTURE(id);
            CHECK_FALSE(icon.empty());
            if (assets && *assets && !icon.empty()) {
                CHECK(fs::is_regular_file(fs::path(assets) / icon));
            }
        }
    }
    CHECK(aimval::weapon_silhouette_id("headhunter") == "sheriff");
    CHECK(aimval::weapon_silhouette_id("tourdeforce") == "operator");
    CHECK(aimval::weapon_silhouette_id("bladestorm") == "melee");
    CHECK(aimval::weapon_silhouette_id("vandal") == "vandal");
}

TEST_CASE("buy menu fits 16:9 and stretched 4:3 and animates open")
{
    struct State {
        std::string gun{"vandal"}, armor{"heavy"};
        av::sim::BuyOriginal original{"classic", "light"};
        std::string carry, notice;
        bool deathmatch = false, guns_only = false;
    };
    const auto root = fs::path(AV_TEST_SOURCE_ROOT);
    nlohmann::json data;
    data["armor"] = av::read_json(root / "data/rulesets/upstream-drills.json").at("combat").at("armor");
    const auto weapons = av::read_json(root / "data/rulesets/upstream-weapons.json");
    for (const auto& weapon : weapons.at("weapons")) data["weapons"][weapon.at("id").get<std::string>()] = weapon;
    // Set AIMVAL_BUY_SHOT to a folder (and AIMVAL_CONTENT to the assets) to keep the frames.
    const char* shots = std::getenv("AIMVAL_BUY_SHOT");

    for (const auto& [width, height] : {std::pair{1920u, 1080u}, std::pair{1280u, 960u}}) {
        CAPTURE(width);
        auto rt = make_target(width, height);
        const auto staged = stage_screens_data("buy-menu");
        av::RmlContext ui(rt.device.Get(), rt.gpu.Get(), staged);
        ui.context().SetDensityIndependentPixelRatio(aimval::buy_menu_ratio(width, height));
        auto* document = ui.context().LoadDocument("ui/screens/buy_menu.rml");
        REQUIRE(document);
        const auto icon = [&](const std::string& id) {
            const auto path = aimval::resolve_equipment_icon(id, [&](std::string_view asset) { return ui.has_asset(asset); });
            return path.empty() ? std::string{} : "/" + path;
        };
        auto* body = document->GetElementById("buy-scale");
        REQUIRE(body);
        document->Show();
        // PNGs are written at the end: encoding one takes longer than the animation being captured.
        std::vector<std::pair<std::string, std::vector<unsigned char>>> kept;
        const auto frame = [&, width = width, height = height](const char* name, bool check_scrim = false) {
            const float scene[4]{0.42f, 0.38f, 0.33f, 1.f};
            rt.gpu->OMSetRenderTargets(1, rt.target.GetAddressOf(), nullptr);
            rt.gpu->ClearRenderTargetView(rt.target.Get(), scene);
            ui.render(static_cast<int>(width), static_cast<int>(height));
            if (!shots && !check_scrim) return;
            D3D11_TEXTURE2D_DESC desc{};
            rt.texture->GetDesc(&desc);
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            Microsoft::WRL::ComPtr<ID3D11Texture2D> copy;
            REQUIRE(SUCCEEDED(rt.device->CreateTexture2D(&desc, nullptr, &copy)));
            rt.gpu->CopyResource(copy.Get(), rt.texture.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            REQUIRE(SUCCEEDED(rt.gpu->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
            if (check_scrim) {
                for (const auto [x, y] : {std::pair{1u, 1u}, std::pair{width - 2, height - 2}}) {
                    const auto* rgb = static_cast<const unsigned char*>(mapped.pData) + y * mapped.RowPitch + x * 4;
                    for (unsigned channel = 0; channel < 3; ++channel) {
                        const float expected = scene[channel] * (255 - 0xbf);
                        CHECK(float(rgb[channel]) == doctest::Approx(expected).epsilon(.06));
                    }
                }
            }
            if (shots) {
                const auto path = (fs::path(shots) / std::format("{}-{}x{}.png", name, width, height)).string();
                auto& pixels = kept.emplace_back(path, std::vector<unsigned char>(std::size_t{width} * height * 4)).second;
                for (unsigned row = 0; row < height; ++row) {
                    std::memcpy(pixels.data() + std::size_t{row} * width * 4,
                                static_cast<const unsigned char*>(mapped.pData) + std::size_t{row} * mapped.RowPitch,
                                std::size_t{width} * 4);
                }
            }
            rt.gpu->Unmap(copy.Get(), 0);
        };
        // RmlUi advances an animation by at most 0.1 s per update, so waiting has to keep drawing.
        const auto wait = [&, width = width, height = height](int ms) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            while (std::chrono::steady_clock::now() < end) {
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
                ui.render(static_cast<int>(width), static_cast<int>(height));
            }
        };
        State state;
        state.guns_only = true;
        const auto waiting = aimval::buy_menu_html(state, data, {}, icon);
        CHECK(waiting.find("action='buy-armor'") == std::string::npos);
        CHECK(waiting.find("item='vandal'") != std::string::npos);
        state.guns_only = false;
        // Load the icons first, then reopen, so the frames measure the animation and not the loading.
        body->SetInnerRML(aimval::buy_menu_html(state, data, {}, icon));
        ui.render(static_cast<int>(width), static_cast<int>(height));
        document->Close();
        document = ui.context().LoadDocument("ui/screens/buy_menu.rml");
        REQUIRE(document);
        body = document->GetElementById("buy-scale");
        document->Show();
        body->SetInnerRML(aimval::buy_menu_html(state, data, {}, icon));
        frame("open-000ms", true);
        wait(40);
        frame("open-040ms");
        wait(50);
        frame("open-090ms");
        wait(200);
        frame("open", true);

        Rml::ElementList tiles;
        document->QuerySelectorAll(tiles, ".buy-tile");
        std::size_t items = 0;
        for (const auto& group : av::sim::buy_groups()) items += group.items.size();
        CHECK(tiles.size() == items);
        auto* detail = document->GetElementById("buy-detail");
        REQUIRE(detail);
        const auto left = [](Rml::Element* e) { return e->GetAbsoluteOffset(Rml::BoxArea::Border).x; };
        const auto top = [](Rml::Element* e) { return e->GetAbsoluteOffset(Rml::BoxArea::Border).y; };
        for (auto* tile : tiles) {
            CHECK(left(tile) >= 0);
            CHECK(left(tile) + tile->GetOffsetWidth() <= left(detail));
            CHECK(tile->GetOffsetHeight() > 60 * aimval::buy_menu_ratio(width, height));
            CHECK(top(tile) + tile->GetOffsetHeight() <= height);
        }
        CHECK(left(detail) + detail->GetOffsetWidth() <= width);
        CHECK(top(detail) + detail->GetOffsetHeight() <= height);

        auto* hovered = document->QuerySelector("[item=operator]");
        REQUIRE(hovered);
        hovered->SetPseudoClass("hover", true);
        for (const auto* id : {"operator", "bucky", "heavy"}) {
            document->GetElementById("buy-detail")->SetInnerRML(
                aimval::buy_detail_html(id, state, data, icon));
            frame("hover-start");
            wait(350);
            frame(std::format("detail-{}", id).c_str());
            auto* panel = document->GetElementById("buy-detail");
            auto* foot = panel->QuerySelector(".buy-dfoot");
            REQUIRE(foot);
            // The last flowing block must end above the status line.
            auto* last = panel->GetChild(panel->GetNumChildren() - 2);
            CHECK(top(last) + last->GetOffsetHeight() <= top(foot));
        }
        if (shots) {
            hovered->SetPseudoClass("hover", false);
            state.armor = "regen";
            body->SetInnerRML(aimval::buy_menu_html(state, data, "regen", icon, "regen"));
            frame("buy-000ms");
            wait(60);
            frame("buy-060ms");
            wait(100);
            frame("buy-160ms");
            wait(350);
            state.notice = "Cannot buy that right now";
            body->SetInnerRML(aimval::buy_menu_html(state, data, {}, icon, {}, "ares"));
            frame("refused");
            wait(550);
            frame("refused-done");
        }
        document->Close();
        for (const auto& [path, pixels] : kept) {
            CHECK(stbi_write_png(path.c_str(), static_cast<int>(width), static_cast<int>(height), 4,
                                 pixels.data(), static_cast<int>(width * 4)));
        }
    }
}

TEST_CASE("buy menu hover sounds once per tile, not on open or redraw")
{
    const auto root = fs::path(AV_TEST_SOURCE_ROOT);
    nlohmann::json data;
    data["armor"] = av::read_json(root / "data/rulesets/upstream-drills.json").at("combat").at("armor");
    const auto weapons = av::read_json(root / "data/rulesets/upstream-weapons.json");
    for (const auto& weapon : weapons.at("weapons")) data["weapons"][weapon.at("id").get<std::string>()] = weapon;
    struct State {
        std::string gun{"vandal"}, armor{"heavy"};
        av::sim::BuyOriginal original{"classic", "light"};
        std::string carry, notice;
        bool deathmatch = false, guns_only = false;
    } state;
    auto rt = make_target(1920, 1080);
    const auto staged = stage_screens_data("buy-menu-hover");
    av::RmlContext ui(rt.device.Get(), rt.gpu.Get(), staged);
    ui.context().SetDensityIndependentPixelRatio(aimval::buy_menu_ratio(1920, 1080));
    auto* document = ui.context().LoadDocument("ui/screens/buy_menu.rml");
    REQUIRE(document);
    const auto draw = [&] {
        document->GetElementById("buy-scale")->SetInnerRML(
            aimval::buy_menu_html(state, data, {}, [](const std::string&) { return std::string{}; }));
        ui.context().Update();
    };
    aimval::BuyHoverSound hover;
    int sounds{};
    document->Show();
    // Animations are still growing the grid right after Show, so let them finish.
    const auto settle = [&] {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
        while (std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            ui.context().Update();
        }
    };
    draw();
    settle();
    const auto move = [&](const char* item, int nudge = 0) {
        auto* tile = document->QuerySelector(std::string("[item=") + item + "]");
        REQUIRE(tile);
        const auto at = tile->GetAbsoluteOffset(Rml::BoxArea::Border);
        const int x = int(at.x) + 20 + nudge, y = int(at.y) + 20;
        hover.pointer(x, y);
        ui.context().ProcessMouseMove(x, y, 0);
        sounds += hover.over(ui.context().GetHoverElement());
        ui.context().Update();
    };
    move("vandal");
    CHECK(sounds == 0); // the pointer was resting there when the menu opened
    move("vandal", 4);
    CHECK(sounds == 0);
    move("phantom");
    CHECK(sounds == 1);
    move("phantom", 6);
    CHECK(sounds == 1);
    state.armor = "light";
    draw();
    move("phantom", 6);
    CHECK(sounds == 1); // redrawn under a resting pointer
    hover.pointer(2, 2);
    ui.context().ProcessMouseMove(2, 2, 0);
    sounds += hover.over(ui.context().GetHoverElement());
    move("phantom");
    CHECK(sounds == 2); // left and entered again
    document->Close();
}

TEST_CASE("combat report maps every weapon in the catalog to an available icon")
{
    const auto catalog = av::read_json(fs::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream-weapons.json");
    const auto* assets = std::getenv("AIMVAL_ASSETS");
    for (const auto& weapon : catalog.at("weapons")) {
        const auto id = weapon.at("id").get<std::string>();
        const auto icon = aimval::combat_report_weapon_texture(id);
        CAPTURE(id);
        CAPTURE(icon);
        CHECK_FALSE(icon.empty());
        if (assets && *assets && !icon.empty()) {
            CHECK(fs::is_regular_file(fs::path(assets) / icon.substr(1)));
        }
    }
}

TEST_CASE("Scoreboard and combat report share all Duel portrait assets")
{
    const auto* assets = std::getenv("AIMVAL_ASSETS");
    for (const auto& agent : aimval::duel_agents) {
        const std::string_view id = agent.id;
        for (int color = 0; color < 8; ++color) {
            const auto expected = id == "vulcan" ? std::format("/ui/kayo_colors/kayo_{}.png", color)
                                                : std::format("/ui/hud/portraits/{}.png", id);
            CAPTURE(id);
            CAPTURE(color);
            CHECK(aimval::agent_portrait_texture(id, color) == expected);
            if (assets && *assets) CHECK(fs::is_regular_file(fs::path(assets) / expected.substr(1)));
        }
    }
}

TEST_CASE("combat_report_rounds_killer_health_without_zero")
{
    aimval::CombatReport report;
    aimval::CombatParticipantReport row;
    row.is_killer = true;
    report.set_killer(row, 0, 0);
    CHECK(report.killer_health == 1);
    CHECK(report.killer_armor == 0);
    report.set_killer(row, 99.4, 49.6);
    CHECK(report.killer_health == 99);
    CHECK(report.killer_armor == 50);
}

TEST_CASE("combat_report_killer_status_names_environment")
{
    auto report = aimval::combat_report_fixture();
    CHECK(aimval::combat_killer_status(report) == "64 HP / 25 Armor left");
    report.opponents.front().is_killer = false;
    report.killer_player_name = "Environment";
    report.killer_health = 0;
    report.killer_armor = 0;
    CHECK(aimval::combat_killer_status(report) == "Environment");
    report.active = false;
    CHECK(aimval::combat_killer_status(report).empty());
}

TEST_CASE("duel_lobby_portraits_use_the_vulcan_color_image")
{
    const auto with_color = aimval::duel_portrait_markup(3, "duel-kayo", true);
    CHECK(with_color.find("/ui/kayo_colors/kayo_3.png") != std::string::npos);
    CHECK(with_color.find("/ui/hud/portraits/kayo.png") == std::string::npos);

    const auto fallback = aimval::duel_portrait_markup(3, "duel-kayo", false);
    CHECK(fallback.find("<img") == std::string::npos);
    CHECK(fallback.find("#89CA63") != std::string::npos);

    CHECK(aimval::is_valid_duel_agent("vulcan"));
    CHECK(aimval::is_valid_duel_agent("kayo"));
    CHECK(aimval::is_valid_duel_agent("miks"));
    CHECK(aimval::is_valid_duel_agent("hush"));
    CHECK(aimval::is_valid_duel_agent("veto"));
    CHECK(aimval::is_valid_duel_agent("waylay"));
    CHECK_FALSE(aimval::is_valid_duel_agent("unknown"));

    const auto vulcan_icon = aimval::duel_agent_portrait_markup("vulcan", 3, "duel-agent-img", true);
    CHECK(vulcan_icon.find("/ui/kayo_colors/kayo_3.png") != std::string::npos);
    const auto kayo_icon = aimval::duel_agent_portrait_markup("kayo", 3, "duel-agent-img", true);
    CHECK(kayo_icon.find("/ui/hud/portraits/kayo.png") != std::string::npos);
    const auto jett_icon = aimval::duel_agent_portrait_markup("jett", 3, "duel-agent-img", true);
    CHECK(jett_icon.find("/ui/hud/portraits/jett.png") != std::string::npos);
    const auto hush_icon = aimval::duel_agent_portrait_markup("hush", 3, "duel-agent-img", true);
    CHECK(hush_icon.find("/ui/hud/portraits/hush.png") != std::string::npos);
    const std::string_view primary = "/ui/hud/portraits/hush.png";
    const std::string_view loading_face = "/local/loading/faces/hush.png";
    const auto only_primary = [&](std::string_view path) { return path == primary; };
    const auto only_fallback = [&](std::string_view path) { return path == loading_face; };
    CHECK(aimval::resolve_agent_picker_portrait("hush", 3, loading_face, only_primary) == primary);
    CHECK(aimval::resolve_agent_picker_portrait("hush", 3, loading_face, only_fallback) == loading_face);
    CHECK(aimval::resolve_agent_picker_portrait("hush", 3, loading_face,
          [](std::string_view) { return false; }).empty());


    CHECK(aimval::agent_portrait_texture("vulcan", -1) == "/ui/kayo_colors/kayo_0.png");
}

TEST_CASE("Combat report outgoing arrow uses the opponent elimination")
{
    const auto root = fs::path(AV_TEST_SOURCE_ROOT);
    std::ifstream source(root / "game" / "screens" / "player_screens.cpp");
    REQUIRE(source.is_open());
    const std::string code((std::istreambuf_iterator<char>(source)), std::istreambuf_iterator<char>());
    CHECK(code.find("side_cls(opp.eliminated, opp.damage_dealt)") != code.npos);
    CHECK(code.find("arrow_rml(opp.eliminated, opp.damage_dealt)") != code.npos);
}

TEST_CASE("combat_report_layout_matches_export")
{
    const auto root = fs::path(AV_TEST_SOURCE_ROOT);
    const auto spec = av::read_json(root / "data" / "ui" / "combat_report.json");
    std::ifstream rml_stream(root / "game" / "screens" / "documents" / "combat_report.rml");
    REQUIRE(rml_stream.is_open());
    const std::string rml((std::istreambuf_iterator<char>(rml_stream)),
                          std::istreambuf_iterator<char>());
    const auto trim = [](std::string_view s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
        return std::string(s);
    };
    const auto style = rml.find("<style>");
    REQUIRE(style != std::string::npos);
    const auto end_style = rml.find("</style>", style);
    REQUIRE(end_style != std::string::npos);
    auto css = rml.substr(style + 7, end_style - style - 7);
    for (auto comment = css.find("/*"); comment != std::string::npos;
         comment = css.find("/*")) {
        const auto end = css.find("*/", comment);
        REQUIRE(end != std::string::npos);
        css.erase(comment, end + 2 - comment);
    }
    const auto rule_for = [&](std::string_view selector) {
        std::string declarations;
        std::size_t start = 0;
        for (auto open = css.find('{'); open != std::string::npos;
             open = css.find('{', start)) {
            const auto close = css.find('}', open);
            REQUIRE(close != std::string::npos);
            auto selectors = std::string_view(css).substr(start, open - start);
            while (!selectors.empty()) {
                const auto comma = selectors.find(',');
                if (trim(selectors.substr(0, comma)) == selector) {
                    declarations += css.substr(open + 1, close - open - 1);
                    break;
                }
                if (comma == std::string_view::npos) break;
                selectors.remove_prefix(comma + 1);
            }
            start = close + 1;
        }
        REQUIRE_MESSAGE(!declarations.empty(), selector);
        return declarations;
    };
    const auto prop_in = [&](std::string_view block, std::string_view prop) {
        const auto needle = std::string(prop) + ":";
        std::string value;
        std::size_t pos = 0;
        while ((pos = block.find(needle, pos)) != std::string::npos) {
            const bool boundary = pos == 0 || std::isspace(static_cast<unsigned char>(block[pos - 1])) || block[pos - 1] == ';';
            if (boundary) {
                const auto start = pos + needle.size();
                const auto end = block.find(';', start);
                REQUIRE(end != std::string::npos);
                value = trim(block.substr(start, end - start));
            }
            pos += needle.size();
        }
        REQUIRE_MESSAGE(!value.empty(), prop);
        return value;
    };

    const auto& L = spec.at("layout");
    const auto& C = spec.at("colors");
    const auto& F = spec.at("fonts");
    const auto px = [](int v) { return std::format("{}px", v); };
    const auto px2 = [](double v) { return std::format("{:.2f}px", v); };
    const auto pt = [](int v) { return std::format("{}pt", v); };

    const auto body = rule_for("body");
    CHECK(prop_in(body, "padding-right") == px(L.at("offsetRight").get<int>()));
    const auto panel = rule_for("#combat-report-panel");
    CHECK(prop_in(panel, "width") == px(L.at("widgetWidth").get<int>()));

    const auto kb_hdr = rule_for("#killed-by-header");
    CHECK(prop_in(kb_hdr, "height") == px(L.at("killedByHeaderHeight").get<int>()));
    CHECK(prop_in(kb_hdr, "background-color") == C.at("panelBg60").get<std::string>());
    const auto kb_sub = rule_for("#killed-by-sub");
    CHECK(prop_in(kb_sub, "font-size") == pt(F.at("labelSizePt").get<int>()));
    CHECK(prop_in(kb_sub, "color") == C.at("cream75").get<std::string>());
    const auto kb_name = rule_for("#cr-killer-name");
    CHECK(prop_in(kb_name, "font-size") == pt(F.at("killerNameSizePt").get<int>()));
    CHECK(prop_in(kb_name, "color") == C.at("cream").get<std::string>());

    const auto col_hdr = rule_for("#cr-column-header");
    CHECK(prop_in(col_hdr, "height") == px(L.at("columnHeaderHeight").get<int>()));
    CHECK(prop_in(col_hdr, "background-color") == C.at("panelBg60").get<std::string>());
    const auto decal = rule_for(".cr-decal-corner");
    CHECK(prop_in(decal, "width") == px(L.at("decalCornerSize").at(0).get<int>()));
    CHECK(prop_in(decal, "height") == px(L.at("decalCornerSize").at(1).get<int>()));
    const auto bar = rule_for(".cr-decal-bar");
    CHECK(prop_in(bar, "width") == px(L.at("headerBarSize").at(0).get<int>()));
    CHECK(prop_in(bar, "height") == px(L.at("headerBarSize").at(1).get<int>()));
    CHECK(prop_in(bar, "background-color") == C.at("cream").get<std::string>());
    const auto col_side = rule_for(".cr-col-side");
    CHECK(prop_in(col_side, "font-size") == pt(F.at("labelSizePt").get<int>()));
    CHECK(prop_in(col_side, "color") == C.at("cream65").get<std::string>());
    const auto col_ctr = rule_for(".cr-col-center");
    CHECK(prop_in(col_ctr, "font-size") == pt(F.at("titleSizePt").get<int>()));
    CHECK(prop_in(col_ctr, "color") == C.at("cream").get<std::string>());

    CHECK(prop_in(rule_for("#cr-body"), "background-color") == C.at("bodyBg25").get<std::string>());
    const auto row = rule_for(".cr-row");
    CHECK(prop_in(row, "height") == px(L.at("rowHeight").get<int>()));
    CHECK(prop_in(row, "background-color") == C.at("rowBg40").get<std::string>());

    for (const char* sel : {".cr-bar-out", ".cr-bar-in"}) {
        const auto b = rule_for(sel);
        CHECK(prop_in(b, "width") == px(L.at("damageBarWidth").get<int>()));
        CHECK(prop_in(b, "height") == px(L.at("rowHeight").get<int>()));
        CHECK(prop_in(b, "background-color") == C.at("damageBar").get<std::string>());
    }
    for (const char* sel : {".cr-dmg-out", ".cr-dmg-in"}) {
        const auto d = rule_for(sel);
        CHECK(prop_in(d, "width") == px(L.at("damageTotalBoxWidth").get<int>()));
        CHECK(prop_in(d, "font-size") == pt(F.at("damageTotalSizePt").get<int>()));
        CHECK(prop_in(d, "color") == C.at("cream").get<std::string>());
    }
    const auto nums = rule_for(".cr-hit-nums");
    CHECK(prop_in(nums, "font-size") == pt(F.at("hitCountSizePt").get<int>()));
    CHECK(prop_in(nums, "color") == C.at("cream").get<std::string>());

    const auto doll = rule_for(".cr-doll");
    CHECK(prop_in(doll, "width") == px(L.at("paperDollWidth").get<int>()));
    CHECK(prop_in(doll, "height") == px(L.at("paperDollHeight").get<int>()));
    const auto d_head = rule_for(".cr-doll-head");
    CHECK(prop_in(d_head, "width") == px2(L.at("paperDollScaledHead").at(0).get<double>()));
    CHECK(prop_in(d_head, "height") == px2(L.at("paperDollScaledHead").at(1).get<double>()));
    const auto d_body = rule_for(".cr-doll-body");
    CHECK(prop_in(d_body, "width") == px2(L.at("paperDollScaledBody").at(0).get<double>()));
    CHECK(prop_in(d_body, "height") == px2(L.at("paperDollScaledBody").at(1).get<double>()));
    const auto d_legs = rule_for(".cr-doll-legs");
    CHECK(prop_in(d_legs, "width") == px2(L.at("paperDollScaledLegs").at(0).get<double>()));
    CHECK(prop_in(d_legs, "height") == px2(L.at("paperDollScaledLegs").at(1).get<double>()));
    const double scale = L.at("paperDollScale").get<double>();
    CHECK(scale == doctest::Approx(L.at("paperDollHeight").get<double>() /
                                  L.at("paperDollUnscaledHeight").get<double>()).epsilon(.0001));
    for (const auto* part : {"Head", "Body", "Legs"}) {
        const auto& raw = L.at(std::string("paperDollRaw") + part);
        const auto& scaled = L.at(std::string("paperDollScaled") + part);
        for (std::size_t i = 0; i < 2; ++i)
            CHECK(std::abs(scaled.at(i).get<double>() - raw.at(i).get<double>() * scale) < .005);
    }
    for (const auto& part : {d_head, d_body, d_legs})
        CHECK(prop_in(part, "image-color") == C.at("cream").get<std::string>());
    // ParticipantCombatInteractionWidget_Desktop dims unhit parts to 50% cream and outlines kills in enemyRed.
    CHECK(css.find("cr-doll-hit") == std::string::npos);
    CHECK(prop_in(rule_for(".cr-doll-off"), "image-color") == C.at("cream50").get<std::string>());
    CHECK(prop_in(rule_for(".cr-hit-off"), "color") == C.at("cream50").get<std::string>());
    CHECK(prop_in(rule_for(".cr-side-kill .cr-arrow-outline"), "image-color") == C.at("enemyRed").get<std::string>());
    const auto& paddings = L.at("paperDollRawPaddings");
    CHECK(prop_in(d_body, "margin-top") == px2(paddings.at(0).get<double>() * scale));
    CHECK(prop_in(d_body, "margin-bottom") == px2(paddings.at(1).get<double>() * scale));
    CHECK(prop_in(d_legs, "margin-top") == px2(paddings.at(2).get<double>() * scale));

    const auto portrait = rule_for(".cr-opp-portrait");
    CHECK(prop_in(portrait, "width") == px(L.at("portraitSize").get<int>()));
    CHECK(prop_in(portrait, "height") == px(L.at("portraitSize").get<int>()));
    const auto weapon = rule_for(".cr-opp-weapon");
    const auto height = L.at("weaponIconMax").at(1).get<int>();
    CHECK(prop_in(weapon, "width") == "auto");
    CHECK(prop_in(weapon, "height") == px(height));
    CHECK(prop_in(weapon, "max-width") == px(L.at("weaponIconMax").at(0).get<int>()));
    CHECK(prop_in(weapon, "max-height") == px(L.at("weaponIconMax").at(1).get<int>()));
    const auto opp_name = rule_for(".cr-opp-name");
    CHECK(prop_in(opp_name, "font-size") == pt(F.at("opponentNameSizePt").get<int>()));
    CHECK(prop_in(opp_name, "color") == C.at("cream75").get<std::string>());

    const auto footer = rule_for("#cr-footer");
    CHECK(prop_in(footer, "padding") == std::format("{}px 8px", L.at("footerPaddingY").get<int>()));
    CHECK(prop_in(footer, "font-size") == pt(F.at("labelSizePt").get<int>()));
    CHECK(prop_in(footer, "color") == C.at("cream50").get<std::string>());
}

TEST_CASE("Lab settings open fully visible and preserve control transitions")
{
    auto rt = make_target(1280, 720);
    const auto data = stage_screens_data("settings-motion");
    av::RmlContext ui(rt.device.Get(), rt.gpu.Get(), data);

    const auto animation_of = [](Rml::Element* element) -> const Rml::AnimationList* {
        const Rml::Property* property = element->GetProperty("animation");
        if (!property || property->unit != Rml::Unit::ANIMATION) return nullptr;
        return &property->value.GetReference<Rml::AnimationList>();
    };
    const auto transition_of = [](Rml::Element* element) -> const Rml::TransitionList* {
        const Rml::Property* property = element->GetProperty("transition");
        if (!property || property->unit != Rml::Unit::TRANSITION) return nullptr;
        return &property->value.GetReference<Rml::TransitionList>();
    };

    auto* settings = ui.context().LoadDocument("ui/screens/settings.rml");
    REQUIRE(settings);
    settings->Show();
    ui.render(1280, 720);

    auto* shell = settings->QuerySelector(".st-shell");
    REQUIRE(shell);
    const auto* shell_animation = animation_of(shell);
    CHECK((shell_animation == nullptr || shell_animation->empty()));

    auto* body = settings->GetElementById("st-body");
    REQUIRE(body);
    if (const char* folder = std::getenv("AIMVAL_LOADING_CAPTURE")) {
        // The same markup toggle_row writes, under the page's own styles.
        const auto row = [](const char* label, const char* on) {
            return std::format("<div class='st-row'><span class='st-row-label es-text'>{}</span>"
                "<div class='st-ctrl'><button class='st-toggle es-control'>{}</button></div></div>", label, on);
        };
        body->SetInnerRML("<div class='st-page'>" + row("Minimap vision cones", "On")
                          + row("Show drill enemies on minimap", "Off") + "</div>");
        rt.gpu->OMSetRenderTargets(1, rt.target.GetAddressOf(), nullptr);
        ui.render(1280, 720);
        D3D11_TEXTURE2D_DESC desc{};
        rt.texture->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
        REQUIRE(SUCCEEDED(rt.device->CreateTexture2D(&desc, nullptr, &staging)));
        rt.gpu->CopyResource(staging.Get(), rt.texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(rt.gpu->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        const auto path = (fs::path(folder) / "settings-row.png").string();
        CHECK(stbi_write_png(path.c_str(), 1280, 720, 4, mapped.pData, int(mapped.RowPitch)) != 0);
        rt.gpu->Unmap(staging.Get(), 0);
    }
    body->SetInnerRML(
        "<div class='st-page'><button class='es-control st-tab'>General</button></div>");
    ui.render(1280, 720);
    auto* page = settings->QuerySelector(".st-page");
    REQUIRE(page);
    const auto* page_animation = animation_of(page);
    CHECK((page_animation == nullptr || page_animation->empty()));

    // port: app/theme-esports.css .st-tab 150ms and .hall-root button 100ms linear.
    auto* tab = settings->QuerySelector(".st-tab");
    REQUIRE(tab);
    const auto* tab_transition = transition_of(tab);
    REQUIRE(tab_transition);
    CHECK_FALSE(tab_transition->none);
    REQUIRE_FALSE(tab_transition->transitions.empty());
    CHECK(tab_transition->transitions.front().duration == doctest::Approx(0.15f));

    // The performance interface mode is AimVal's reduced-motion equivalent.
    settings->SetClass("es-ui-performance", true);
    ui.render(1280, 720);
    const auto* reduced = animation_of(page);
    CHECK((reduced == nullptr || reduced->empty()));

    // Windows reduced motion and AIMVAL_REDUCED_MOTION keep the final state only.
    settings->SetClass("es-ui-performance", false);
    settings->SetClass("es-ui-reduced-motion", true);
    ui.render(1280, 720);
    const auto* reduced_motion = animation_of(page);
    CHECK((reduced_motion == nullptr || reduced_motion->empty()));
    const auto* reduced_shell = animation_of(shell);
    CHECK((reduced_shell == nullptr || reduced_shell->empty()));
    const auto* reduced_tab = transition_of(tab);
    const bool no_reduced_transition = reduced_tab == nullptr || reduced_tab->none;
    CHECK(no_reduced_transition);
    settings->Close();
}

TEST_CASE("VALORANT import panel reveals with the tool animation")
{
    auto rt = make_target(1280, 720);
    const auto data = stage_screens_data("import-motion");
    av::RmlContext ui(rt.device.Get(), rt.gpu.Get(), data);

    auto* import = ui.context().LoadDocument("ui/screens/valorant_import.rml");
    REQUIRE(import);
    import->Show();
    auto* body = import->GetElementById("vi-body");
    REQUIRE(body);
    body->SetInnerRML(
        "<button class='vi-drop'>Drop settings files here</button>"
        "<p class='vi-note vi-ask'>Could not read settings.</p>");
    ui.render(1280, 720);

    auto* panel = import->GetElementById("vi-panel");
    REQUIRE(panel);
    const auto animation_of = [](Rml::Element* element) -> const Rml::AnimationList* {
        const Rml::Property* property = element->GetProperty("animation");
        if (!property || property->unit != Rml::Unit::ANIMATION) return nullptr;
        return &property->value.GetReference<Rml::AnimationList>();
    };
    const auto transition_of = [](Rml::Element* element) -> const Rml::TransitionList* {
        const Rml::Property* property = element->GetProperty("transition");
        if (!property || property->unit != Rml::Unit::TRANSITION) return nullptr;
        return &property->value.GetReference<Rml::TransitionList>();
    };
    const auto* panel_animation = animation_of(panel);
    REQUIRE(panel_animation);
    REQUIRE_FALSE(panel_animation->empty());
    CHECK(panel_animation->front().name == "vi-tool-in");
    CHECK(panel_animation->front().duration == doctest::Approx(0.18f));

    const auto* shade_animation = animation_of(import);
    REQUIRE(shade_animation);
    REQUIRE_FALSE(shade_animation->empty());
    CHECK(shade_animation->front().name == "vi-shade-in");
    CHECK(shade_animation->front().duration == doctest::Approx(0.18f));

    // port: app/valorant-import.css .valorant-import-drop 0.15s transition.
    auto* drop = import->QuerySelector(".vi-drop");
    REQUIRE(drop);
    const auto* drop_transition = transition_of(drop);
    REQUIRE(drop_transition);
    CHECK_FALSE(drop_transition->none);
    REQUIRE_FALSE(drop_transition->transitions.empty());
    CHECK(drop_transition->transitions.front().duration == doctest::Approx(0.15f));

    // Import failures reuse the upstream es-tool-ask reveal.
    auto* ask = import->QuerySelector(".vi-ask");
    REQUIRE(ask);
    const auto* ask_animation = animation_of(ask);
    REQUIRE(ask_animation);
    REQUIRE_FALSE(ask_animation->empty());
    CHECK(ask_animation->front().name == "vi-tool-in");
    CHECK(ask_animation->front().duration == doctest::Approx(0.2f));

    // Performance mode and reduced motion stop the import reveals too.
    import->SetClass("es-ui-performance", true);
    ui.render(1280, 720);
    CHECK((animation_of(panel) == nullptr || animation_of(panel)->empty()));
    import->SetClass("es-ui-performance", false);
    import->SetClass("es-ui-reduced-motion", true);
    ui.render(1280, 720);
    CHECK((animation_of(panel) == nullptr || animation_of(panel)->empty()));
    CHECK((animation_of(import) == nullptr || animation_of(import)->empty()));
    const auto* reduced_drop = transition_of(drop);
    const bool no_reduced_drop_transition = reduced_drop == nullptr || reduced_drop->none;
    CHECK(no_reduced_drop_transition);
    import->Close();
}

TEST_CASE("menu themes recolor stylesheets and the logo")
{
    using aimval::resolve_theme;
    const auto& emerald = resolve_theme("Emerald", true);
    CHECK(aimval::recolor("a { color: #ff4655; b: #22ffc421; c: rgba(255, 70, 85, 0.14); }", emerald) ==
          "a { color: #5dde89; b: #22ffc421; c: #5dde8924; }");
    CHECK(aimval::themed_asset("ui/brand/aimval-logo.svg", "#ff0000 #ffffff", emerald) == "#5dde89 #ffffff");
    CHECK(resolve_theme("Miku", true).name == "AimVal Red");
    CHECK(resolve_theme("System", false).name == "Light");
}


TEST_CASE("menu themes resolve hover, pressed and focus styles")
{
    const auto staged = stage_screens_data("lab-chrome-states");
    auto target = make_target(640, 480);
    av::RmlContext ui(target.device.Get(), target.gpu.Get(), staged);
    const auto& emerald = aimval::resolve_theme("Emerald", true);
    ui.set_asset_filter([&](std::string_view name, std::string content) {
        return aimval::themed_asset(name, std::move(content), emerald);
    });
    auto& context = ui.context();
    auto* screen = context.LoadDocumentFromMemory(
        "<rml><head><link type='text/rcss' href='/ui/theme.rcss'/>"
        "<link type='text/rcss' href='/ui/screens/screens.rcss'/></head>"
        "<body class='es-bg' style='font-family:Roboto;'>"
        "<div id='lab-header'><button id='test-nav' class='lab-nav-button'><span>Drills</span></button></div>"
        "<button id='test-card' class='theme-card'>"
        "<span id='test-preview' class='theme-screen theme-preview-" +
        std::to_string(&emerald - aimval::themes.data()) + "'>Emerald</span></button></body></rml>");
    REQUIRE(screen);
    screen->Show();
    ui.render(640, 480);
    auto* nav = screen->GetElementById("test-nav");
    auto* card = screen->GetElementById("test-card");
    auto* preview = screen->GetElementById("test-preview");
    REQUIRE(nav);
    REQUIRE(card);
    REQUIRE(preview);
    const auto idle = preview->GetProperty<Rml::Colourb>("background-color");
    const auto card_offset = card->GetAbsoluteOffset(Rml::BoxArea::Border);
    context.ProcessMouseMove(int(card_offset.x + 30), int(card_offset.y + 30), 0);
    ui.render(640, 480);
    CHECK(card->IsPseudoClassSet("hover"));
    const auto hover = preview->GetProperty<Rml::Colourb>("background-color");
    CHECK(hover == Rml::Colourb(13, 15, 17, 255));
    CHECK(hover != idle);
    context.ProcessMouseButtonDown(0, 0);
    ui.render(640, 480);
    CHECK(card->IsPseudoClassSet("active"));
    CHECK(preview->GetProperty<Rml::Colourb>("background-color") == hover);
    context.ProcessMouseButtonUp(0, 0);
    context.ProcessMouseMove(0, 0, 0);
    context.ProcessKeyDown(Rml::Input::KI_TAB, Rml::Input::KM_SHIFT);
    ui.render(640, 480);
    CHECK(nav->IsPseudoClassSet("focus-visible"));
    CHECK(nav->GetProperty<Rml::Colourb>("border-top-color") == Rml::Colourb(93, 222, 137, 255));
    const auto nav_offset = nav->GetAbsoluteOffset(Rml::BoxArea::Border);
    context.ProcessMouseMove(int(nav_offset.x + 10), int(nav_offset.y + 10), 0);
    ui.render(640, 480);
    CHECK(nav->IsPseudoClassSet("hover"));
    const auto nav_hover = nav->GetProperty<Rml::Colourb>("background-color");
    CHECK(nav_hover == Rml::Colourb(238, 240, 242, 38));
    context.ProcessMouseButtonDown(0, 0);
    ui.render(640, 480);
    CHECK(nav->IsPseudoClassSet("active"));
    CHECK(nav->GetProperty<Rml::Colourb>("background-color") == Rml::Colourb(238, 240, 242, 59));
    context.ProcessMouseButtonUp(0, 0);
    screen->Close();
}


TEST_CASE("Ko-fi title bar action resolves to the confirmed support page")
{
    const auto* url = aimval::title_bar_link("open-kofi");
    REQUIRE(url);
    CHECK(std::wstring_view(url) == L"https://ko-fi.com/bambooz");
    CHECK(aimval::title_bar_link("nav-profile") == nullptr);
}

TEST_CASE("Lab Home offers the drill shelves and real navigation actions")
{
    const auto staged = stage_screens_data("lab-home-actions");
    auto target = make_target(1280, 720);
    av::RmlContext ui(target.device.Get(), target.gpu.Get(), staged);
    auto* document = ui.context().LoadDocument("ui/screens/lobby.rml");
    REQUIRE(document);
    CHECK(document->GetElementById("home-recent"));
    CHECK(document->GetElementById("home-workshop"));
    auto* home = document->GetElementById("home-screen");
    REQUIRE(home);
    CHECK(home->QuerySelector("#home-workshop-title"));
    CHECK_FALSE(home->QuerySelector(".home-main .home-mode-icon"));
    CHECK(document->GetElementById("btn-duels-drawer")->GetInnerRML() == "Servers");
    CHECK_FALSE(document->QuerySelector("[action=host-deathmatch]"));
    CHECK(home->QuerySelector("[action=home-page][shelf='1'][step='1']"));
    CHECK(home->QuerySelector(".home-duels #home-standings-rows"));
    CHECK(home->QuerySelector(".home-duels [action=home-standings]"));
    CHECK(home->QuerySelector("[action=servers]"));
    CHECK(home->QuerySelector("[action=online]"));
    document->Close();
}

TEST_CASE("Standings fills the directory to the bottom margin and scrolls under its header")
{
    const auto staged = stage_screens_data("standings-directory-layout");
    for (const auto [width, height] : {std::pair{1024, 720}, std::pair{1920, 1080}, std::pair{2560, 1440}}) {
        CAPTURE(width);
        auto target = make_target(width, height);
        av::RmlContext ui(target.device.Get(), target.gpu.Get(), staged);
        auto* doc = ui.context().LoadDocument("ui/screens/servers.rml");
        REQUIRE(doc);
        doc->SetClass("standings-page", true);
        auto header = doc->CreateElement("div");
        header->SetId("lab-header");
        doc->InsertBefore(std::move(header), doc->GetChild(0));
        doc->GetElementById("directory-tools")->SetProperty("display", "none");
        auto* columns = doc->GetElementById("directory-head");
        auto* list = doc->GetElementById("server-list");
        REQUIRE(columns);
        REQUIRE(list);
        columns->SetInnerRML("<div class='directory-row standings-row'>"
            "<button class='es-quiet directory-label'>Place</button>"
            "<button class='es-quiet directory-label wide'>Player</button>"
            "<button class='es-quiet directory-label'>Wins</button></div>");
        std::string rows;
        for (int i = 0; i < 40; ++i) {
            rows += std::format("<div class='directory-row standings-row {}'><span>{}</span>"
                "<span class='wide'>Player{}</span><span>42</span></div>",
                i == 24 ? "standing-self es-red-wash" : "", i + 1, i == 24 ? " You" : "");
        }
        list->SetInnerRML(rows);
        doc->Show();
        ui.render(width, height);
        const auto origin = list->GetAbsoluteOffset(Rml::BoxArea::Border);
        const auto size = list->GetBox().GetSize(Rml::BoxArea::Border);
        CHECK(origin.y + size.y == doctest::Approx(height - 24.f));
        const auto right = [](Rml::Element* element) {
            return element->GetAbsoluteOffset(Rml::BoxArea::Border).x + element->GetOffsetWidth();
        };
        auto* label_row = columns->GetChild(0);
        auto* data_row = list->GetChild(0);
        for (int i = 0; i < 3; ++i)
            CHECK(right(label_row->GetChild(i)) == doctest::Approx(right(data_row->GetChild(i))).epsilon(0.001));
        auto* number = data_row->GetChild(2);
        CHECK(Rml::ElementUtilities::GetStringWidth(number, "111") == Rml::ElementUtilities::GetStringWidth(number, "888"));
        REQUIRE(list->GetScrollHeight() > list->GetClientHeight());
        list->SetScrollTop(100.f);
        ui.render(width, height);
        CHECK(list->GetScrollTop() == doctest::Approx(100.f));
        CHECK(list->GetAbsoluteOffset(Rml::BoxArea::Border).y == doctest::Approx(origin.y));
        auto* mine = list->QuerySelector(".standing-self");
        REQUIRE(mine);
        mine->ScrollIntoView({Rml::ScrollAlignment::Nearest, Rml::ScrollAlignment::Nearest,
                              Rml::ScrollBehavior::Instant, Rml::ScrollParentage::Closest});
        ui.render(width, height);
        const float my_top = mine->GetAbsoluteOffset(Rml::BoxArea::Border).y;
        CHECK(my_top >= origin.y);
        CHECK(my_top + mine->GetOffsetHeight() <= origin.y + size.y);
        doc->Close();
    }
}

TEST_CASE("Home cards fit the viewport and the standings preview displays whole rows")
{
    const auto staged = stage_screens_data("lab-home-layout");
    const char* shots = std::getenv("AIMVAL_HOME_SHOT");
    for (const auto [width, height] : {std::pair{1280, 720}, std::pair{1920, 1080},
                                       std::pair{2560, 1440}, std::pair{3440, 1440}}) {
        CAPTURE(width);
        CAPTURE(height);
        auto rt = make_target(width, height);
        av::RmlContext ui(rt.device.Get(), rt.gpu.Get(), staged);
        const auto& theme = aimval::resolve_theme(std::getenv("AIMVAL_HOME_LIGHT") ? "Light" : "AimVal Red", true);
        ui.set_asset_filter([&](std::string_view name, std::string content) {
            return aimval::themed_asset(name, std::move(content), theme);
        });
        auto* doc = ui.context().LoadDocument("ui/screens/lobby.rml");
        REQUIRE(doc);
        doc->SetClass("home-active", true);
        doc->SetClass("lab-shell", true);
        doc->QuerySelector(".tb")->SetClass("lab-context", true);
        auto header = doc->CreateElement("div");
        header->SetId("lab-header");
        header->SetInnerRML("<div id='lab-brand' class='lab-brand'>AimVal</div><div class='lab-nav'>"
                            "<button class='lab-nav-button on'><span>Home</span></button><button class='lab-nav-button'><span>Drills</span></button>"
                            "<button class='lab-nav-button'><span>Practice</span></button><button class='lab-nav-button'><span>Playlists</span></button>"
                            "<button class='lab-nav-button'><span>Collection</span></button><button class='lab-nav-button'><span>Creator</span></button>"
                            "<button class='lab-nav-button'><span>Workshop</span></button><button class='lab-nav-button'><span>Calibration</span></button></div>");
        auto* installed = doc->InsertBefore(std::move(header), doc->GetChild(0));
        const std::string_view version = width == 1280 ? "0.3.2-dev.g012345678901" : "";
        auto* brand = installed->GetElementById("lab-brand");
        aimval::apply_title_brand(ui, brand, version);
        auto* version_label = brand->QuerySelector(".brand-version");
        installed->SetClass("has-build-version", !version.empty());
        if (version.empty()) {
            CHECK_FALSE(version_label);
        } else {
            REQUIRE(version_label);
            CHECK(version_label->GetInnerRML() == version);
        }
        auto backdrop = doc->CreateElement("div");
        backdrop->SetClass("lab-backdrop", true);
        backdrop->SetInnerRML("<div class='lab-backdrop-art' style='decorator: image(/ui/menu/lab-home-poster.jpg cover)'/>"
                              "<div class='lab-backdrop-shade'/>");
        doc->InsertBefore(std::move(backdrop), doc->GetChild(0));
        const auto find = [&](const char* id) { return doc->GetElementById(id); };
        const bool vertical = doc->QuerySelector(".home-standings-card");
        for (const char* id : {"home-recent", "home-workshop"}) {
            const bool workshop = std::string_view(id) == "home-workshop";
            auto* track = find(id);
            track->SetClass("home-track-full", true);
            const int columns = (width - 48 - (width < 1440 ? 365 : 415) + 15) / 250;
            std::string cards;
            for (int i = 0; i < columns; ++i) {
                const auto map = i % 2 == 0 ? "ascent" : "bonsai";
                cards += std::format(
                    "<div class='home-drill'><button class='home-drill-hit' action='{}' code='0123456789abcdef' ranked='1'>"
                    "<menu-clip class='home-photo home-shelf-photo' still='/ui/menu/maps/{}-large.jpg'/>"
                    "<menu-clip class='home-drill-shade' still='/ui/menu/home/{}.png' stretch=''/>"
                    "{}<div class='home-drill-copy'><strong title='{}'>{}</strong><span>{}</span></div></button></div>",
                    workshop ? "home-workshop-play" : "home-start", map,
                    workshop && vertical ? "tile-shade" : "drill-shade",
                    workshop ? "" : "<menu-clip class='home-minimap' still='/ui/menu/maps/ascent-minimap.png' stretch=''/>",
                    i == 0 && workshop ? "A Workshop practice map with an unusually long name" :
                    workshop ? "Workshop practice" : "Recent practice",
                    i == 0 && workshop ? "A Workshop practice map&#8230;" :
                    workshop ? "Workshop practice" : "Recent practice", i % 2 == 0 ? "Ascent" : "Split");
            }
            track->SetInnerRML(cards);
        }
        find("home-training-detail")->SetInnerRML("<strong>Recent practice</strong><span class='es-muted'>Ascent</span>"
            "<div class='home-tools'><button class='es-primary' action='home-start'>Play again</button>"
            "<button class='es-control' action='nav-drills'>Browse drills</button></div>");
        find("home-playlists-detail")->SetInnerRML("<strong>Practice playlist</strong><span class='es-muted'>4 drills</span>"
            "<div class='home-tools'><button class='es-control' action='home-playlist'>Start playlist</button>"
            "<button class='es-control' action='nav-playlists'>Manage</button></div>");
        find("home-loadout-art")->SetInnerRML("<div class='home-skin-image' style='decorator: image(/ui/menu/collection/guardian--default.webp contain)'/>");
        find("home-loadout-detail")->SetInnerRML("<div class='home-skin-details'><div class='home-skin-name'>"
            "<strong>Guardian</strong><span class='es-muted'>Default</span></div></div>"
            "<div class='home-tools'><button class='es-control' action='collection'>Open collection</button>"
            "<button class='es-control home-arrow' disabled='' aria-label='Previous skin'/><button class='es-control home-arrow' disabled='' aria-label='Next skin'/></div>");
        auto* list = find("home-standings-rows");
        std::string rows;
        const int count = vertical ? 12 : 3;
        for (int rank = 1; rank <= count; ++rank) {
            rows += std::format("<div class='home-standing'><span class='home-standing-rank es-muted'>{}</span>"
                "<menu-clip class='home-standing-avatar' still='/ui/kayo_colors/kayo_0.png'/>"
                "<div class='home-standing-copy'><strong title='{}'>{}</strong><span class='es-muted'>{} wins</span></div></div>",
                rank, rank == 1 ? "A very long player display name to exercise overflow" : "Player",
                rank == 1 ? "A very long player&#8230;" : "Player", count - rank + 1);
        }
        list->SetInnerRML(rows);
        find("home-rooms")->SetInnerRML("<button class='home-room' action='join-server' code='local-room'>"
            "<menu-clip class='home-photo' still='/ui/menu/maps/ascent-large.jpg'/>"
            "<div class='home-room-shade'/><div class='home-room-shade-bottom'/>"
            "<div class='home-room-line'><strong>Practice room</strong><span>1 / 2</span></div>"
            "<div class='home-room-line'><span>Ascent</span><span class='home-server-join'>Join</span></div></button>");
        doc->SetClass("es-ui-performance", true);
        doc->Show();
        ui.context().SetDimensions({width, height});
        ui.context().Update();
        ui.render(width, height);
        if (shots) {
            D3D11_TEXTURE2D_DESC desc{};
            rt.texture->GetDesc(&desc);
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            Microsoft::WRL::ComPtr<ID3D11Texture2D> copy;
            REQUIRE(SUCCEEDED(rt.device->CreateTexture2D(&desc, nullptr, &copy)));
            rt.gpu->CopyResource(copy.Get(), rt.texture.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            REQUIRE(SUCCEEDED(rt.gpu->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
            const auto path = (fs::path(shots) / std::format("home-{}x{}.png", width, height)).string();
            CHECK(stbi_write_png(path.c_str(), width, height, 4, mapped.pData, int(mapped.RowPitch)));
            rt.gpu->Unmap(copy.Get(), 0);
        }
        const auto y = [](Rml::Element* el) { return el->GetAbsoluteOffset(Rml::BoxArea::Border).y; };
        const auto bottom = [&](Rml::Element* el) { return y(el) + el->GetOffsetHeight(); };
        auto* tiles = doc->QuerySelector(".home-tiles");
        CHECK(bottom(tiles) <= float(height));
        CHECK(tiles->GetOffsetHeight() > (height <= 800 ? 152.f : 192.f));
        CHECK(find("home-loadout-art")->GetOffsetHeight() >= (height <= 800 ? 70.f : 120.f));
        CHECK(y(list->GetChild(1)) >= bottom(list->GetChild(0)));
        const int shown = height <= 800 ? 3 : height >= 1250 ? 7 : 5;
        CHECK(list->GetClientHeight() == doctest::Approx(shown * 48.f));
        CHECK(list->GetScrollHeight() == list->GetClientHeight());
        CHECK(bottom(list->GetChild(shown - 1)) == doctest::Approx(bottom(list)));
        CHECK_FALSE(list->GetChild(shown)->IsVisible(true));
        CHECK(find("home-rooms")->QuerySelector("button[action=join-server]"));
        auto* workshop_card = doc->QuerySelector("#home-workshop [action=home-workshop-play][code='0123456789abcdef'][ranked='1']");
        REQUIRE(workshop_card);
        CHECK(workshop_card->QuerySelector("strong")->GetAttribute<Rml::String>("title", "") ==
              "A Workshop practice map with an unusually long name");
        CHECK(doc->QuerySelector(".home-standings-card [action=home-standings]"));
        const float list_height = list->GetClientHeight();
        for (const char* state : {"Loading standings...", "Top players will show up here.", "Standings unavailable."}) {
            list->SetInnerRML(std::format("<span class='es-muted'>{}</span>", state));
            ui.render(width, height);
            CHECK(list->GetClientHeight() == list_height);
        }
        if (width == 1280) {
            doc->SetClass("home-chat-open", true);
            auto* chat = find("home-chat-body");
            chat->SetClass("hidden", false);
            ui.render(width, height);
            CHECK(bottom(list) <= y(chat));
            CHECK(list->GetScrollHeight() == list->GetClientHeight());
        }
        doc->Close();
    }
}

TEST_CASE("Lab title version leaves localized navigation and account controls inside 1280x720")
{
    const auto staged = stage_screens_data("lab-title-version");
    const auto source = fs::path(AV_TEST_SOURCE_ROOT);
    const auto assets = source / "private/data/ui/brand";
    if (fs::is_directory(assets)) fs::copy(assets, staged / "ui/brand", fs::copy_options::recursive);
    auto rt = make_target(1280, 720);
    av::RmlContext ui(rt.device.Get(), rt.gpu.Get(), staged);
    constexpr std::string_view version = "0.3.2-dev.g012345678901";
    for (const auto& locale : aimval::supported_locales) {
        CAPTURE(locale.id);
        const auto catalog = aimval::I18nCatalog::load(source / "data", locale.id);
        std::string nav;
        for (const auto* label : {"Home", "Drills", "Practice", "Playlists", "Collection", "Creator", "Workshop", "Calibration"}) {
            nav += "<button class='lab-nav-button'><span>" +
                   Rml::StringUtilities::EncodeRml(catalog.translate(label)) + "</span></button>";
        }
        auto* doc = ui.context().LoadDocumentFromMemory(
            "<rml><head><link type='text/rcss' href='/ui/theme.rcss'/></head><body>"
            "<div id='lab-header' class='has-build-version'><div class='lab-brand'>AimVal</div><div class='lab-nav'>" + nav +
            "</div><div class='lab-utility'><button class='lab-utility-button lab-kofi'>"
            "<span class='lab-kofi-cup'/><span>Ko-fi</span></button>"
            "<button id='lab-profile' class='lab-utility-button'><span class='lab-account-icon'/>"
            "<span id='lab-profile-label'/></button><button class='lab-utility-button lab-icon-button'/>"
            "<button class='lab-utility-button lab-icon-button'/></div></div></body></rml>");
        REQUIRE(doc);
        auto* brand = doc->QuerySelector(".lab-brand");
        REQUIRE(brand);
        aimval::apply_title_brand(ui, brand, version);
        doc->Show();
        for (const auto& name : {catalog.translate("Discord sign in"),
                                  std::string("A very long Discord display name for the title bar")}) {
            CAPTURE(name);
            doc->GetElementById("lab-profile-label")->SetInnerRML(Rml::StringUtilities::EncodeRml(name));
            ui.render(1280, 720);
            auto* version_label = brand->QuerySelector(".brand-version");
            REQUIRE(version_label);
            CHECK(version_label->GetInnerRML() == version);
            Rml::ElementList controls;
            doc->QuerySelectorAll(controls, "#lab-header button");
            REQUIRE(controls.size() == 12);
            const auto nav_y = controls.front()->GetAbsoluteOffset(Rml::BoxArea::Border).y;
            const auto brand_pos = brand->GetAbsoluteOffset(Rml::BoxArea::Border);
            CHECK(nav_y < brand_pos.y + brand->GetOffsetHeight());
            for (auto* button : controls) {
                const auto pos = button->GetAbsoluteOffset(Rml::BoxArea::Border);
                CHECK(pos.x >= 24.f);
                CHECK(pos.x + button->GetOffsetWidth() <= 1256.5f);
                if (button->IsClassSet("lab-nav-button")) {
                    CHECK(pos.y == doctest::Approx(nav_y));
                    auto* label = button->GetChild(0);
                    REQUIRE(label);
                    CHECK(label->GetOffsetWidth() <= button->GetClientWidth());
                }
            }
        }
        doc->Close();
    }
}


TEST_CASE("Home presence and chat dock are Home-only and chat fits a small window")
{
    const auto staged = stage_screens_data("lab-home-social");
    auto target = make_target(640, 480);
    av::RmlContext ui(target.device.Get(), target.gpu.Get(), staged);
    auto* document = ui.context().LoadDocument("ui/screens/lobby.rml");
    REQUIRE(document);
    auto* count = document->GetElementById("home-online-count");
    auto* dock = document->GetElementById("home-global-chat");
    auto* toggle = document->GetElementById("home-chat-toggle");
    auto* body = document->GetElementById("home-chat-body");
    auto* log = document->GetElementById("home-chat-log");
    REQUIRE(count);
    REQUIRE(dock);
    REQUIRE(toggle);
    REQUIRE(body);
    REQUIRE(log);
    REQUIRE(document->GetElementById("home-chat-global"));
    auto* private_tab = document->GetElementById("home-chat-private");
    REQUIRE(private_tab);
    CHECK(private_tab->IsClassSet("hidden"));
    REQUIRE(document->GetElementById("home-chat-show-global"));
    REQUIRE(document->QuerySelector("[action=home-chat-settings]"));
    document->Show();
    ui.render(640, 480);
    CHECK_FALSE(dock->IsVisible(true));
    document->SetClass("home-active", true);
    ui.render(640, 480);
    CHECK(count->IsVisible(true));
    CHECK(dock->IsVisible(true));
    CHECK_FALSE(body->IsVisible(true));
    CHECK(toggle->GetAttribute<Rml::String>("aria-expanded", "") == "false");
    body->SetClass("hidden", false);
    std::string rows;
    for (int i = 0; i < 50; ++i) rows += "<div class='home-chat-line'>Test message</div>";
    log->SetInnerRML(rows);
    ui.render(640, 480);
    CHECK(body->IsVisible(true));
    auto* home = document->GetElementById("home-screen");
    home->SetScrollTop(home->GetScrollHeight());
    ui.render(640, 480);
    const auto at = body->GetAbsoluteOffset(Rml::BoxArea::Border);
    CHECK(at.x >= 0.f);
    CHECK(at.y >= 0.f);
    CHECK(at.x + body->GetOffsetWidth() <= 640.f);
    CHECK(at.y + body->GetOffsetHeight() <= 480.f);
    CHECK(log->GetScrollHeight() > log->GetClientHeight());
    document->SetClass("updates-open", true);
    ui.render(640, 480);
    CHECK_FALSE(dock->IsVisible(true));
    document->SetClass("updates-open", false);
    body->SetClass("hidden", true);
    for (const auto [width, height] : {std::pair{1280, 720}, std::pair{1920, 1080}}) {
        ui.render(width, height);
        CHECK(toggle->GetAttribute<Rml::String>("aria-label", "") == "Expand chat");
        CHECK(toggle->GetOffsetWidth() == doctest::Approx(toggle->GetOffsetHeight()));
        auto* main = document->QuerySelector(".home-main");
        REQUIRE(main);
        CHECK(dock->GetAbsoluteOffset(Rml::BoxArea::Border).x >=
              main->GetAbsoluteOffset(Rml::BoxArea::Border).x + main->GetOffsetWidth());
    }
    document->Close();
}

TEST_CASE("Home clip loops its video frames and rejects unavailable files")
{
    constexpr int side = 64;
    const auto folder = fs::path(AV_TEST_SCRATCH) / "home-clip-loop";
    fs::create_directories(folder);
    // Two SDR frames (gray then silver), generated with ffmpeg for this test.
    const auto valid = fs::path(AV_TEST_SOURCE_ROOT) / "apps/tests/fixtures/home-clip.mp4";
    const auto broken = folder / "broken.mp4";
    const auto missing = folder / "missing.mp4";
    std::ofstream(broken, std::ios::binary) << "unreadable clip";
    std::vector<av::MenuClipFrame> frames;
    std::stop_source stopped;
    av::play_menu_clip(valid, stopped.get_token(), {}, [&](av::MenuClipFrame frame) {
        frames.push_back(std::move(frame));
        if (frames.size() == 3) stopped.request_stop();
    });
    REQUIRE(frames.size() == 3);
    for (const auto& frame : frames) {
        CHECK(frame.width == side);
        CHECK(frame.height == side);
        REQUIRE(frame.bgrx.size() == side * side * 4);
        CHECK(frame.bgrx.front() > 0);
    }
    CHECK(frames[0].bgrx.front() < frames[1].bgrx.front());
    CHECK(frames[0].bgrx.front() == frames[2].bgrx.front());
    for (const auto& bad : {missing, broken}) {
        av::play_menu_clip(bad, {}, {}, [](av::MenuClipFrame) { FAIL("Invalid clip produced a frame"); });
    }

    auto target = make_target(side, side);
    av::RmlD3D11 renderer(target.device.Get(), target.gpu.Get());
    struct DrawResources {
        av::RmlD3D11& renderer;
        Rml::TextureHandle texture{};
        Rml::CompiledGeometryHandle geometry{};
        ~DrawResources()
        {
            renderer.ReleaseTexture(texture);
            renderer.ReleaseGeometry(geometry);
        }
    } draw{renderer};
    Rml::Mesh quad;
    Rml::MeshUtilities::GenerateQuad(quad, {}, {side, side}, {255, 255, 255, 255});
    draw.geometry = renderer.CompileGeometry(quad.vertices, quad.indices);
    REQUIRE(draw.geometry);
    D3D11_TEXTURE2D_DESC desc{};
    target.texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> copy;
    REQUIRE(SUCCEEDED(target.device->CreateTexture2D(&desc, nullptr, &copy)));
    // Playback can overwrite an unconsumed frame, so submit the decoded sequence directly.
    for (const auto& frame : frames) {
        REQUIRE(renderer.update_video_texture(draw.texture, frame.bgrx.data(), {side, side}));
        const float black[]{0, 0, 0, 1};
        target.gpu->ClearRenderTargetView(target.target.Get(), black);
        renderer.begin(side, side);
        renderer.RenderGeometry(draw.geometry, {}, draw.texture);
        renderer.end();
        target.gpu->CopyResource(copy.Get(), target.texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(target.gpu->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        const auto red = static_cast<const unsigned char*>(mapped.pData)[mapped.RowPitch * 32 + 32 * 4];
        target.gpu->Unmap(copy.Get(), 0);
        CHECK(std::abs(int(red) - frame.bgrx[2]) <= 2);
    }
}

TEST_CASE("RmlUi file textures upload a full mip chain")
{
    const auto folder = fs::path(AV_TEST_SCRATCH) / "menu-mips";
    fs::create_directories(folder);
    constexpr unsigned width = 320;
    constexpr unsigned height = 181;
    const std::vector<Rml::byte> pixels(width * height * 4, 255);
    REQUIRE(stbi_write_png((folder / "mips.png").string().c_str(), width, height,
                           4, pixels.data(), width * 4) != 0);
    auto rt = make_target(64, 64);
    av::RmlContext ui(rt.device.Get(), rt.gpu.Get(), folder);
    av::RmlD3D11 renderer(rt.device.Get(), rt.gpu.Get());
    const auto describe = [](Rml::TextureHandle handle) {
        REQUIRE(handle);
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        reinterpret_cast<ID3D11ShaderResourceView*>(handle)->GetResource(&resource);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        REQUIRE(SUCCEEDED(resource.As(&texture)));
        D3D11_TEXTURE2D_DESC description{};
        texture->GetDesc(&description);
        return description;
    };
    Rml::Vector2i dimensions;
    const auto file = renderer.LoadTexture(dimensions, "/mips.png");
    const auto file_desc = describe(file);
    CHECK(file_desc.Width == width);
    CHECK(file_desc.Height == height);
    CHECK(file_desc.MipLevels == std::bit_width(width));
    renderer.ReleaseTexture(file);

    const auto generated = renderer.GenerateTexture(pixels, dimensions);
    CHECK(describe(generated).MipLevels == 1);
    renderer.ReleaseTexture(generated);

    if (std::getenv("AIMVAL_BENCH_MENU_TEXTURES")) {
        const auto assets = fs::path(AV_TEST_SOURCE_ROOT) / "assets-local/ui";
        constexpr const char* paths[]{"menu/collection/vandal--vct-2025-vandal.webp",
            "menu/collection/vandal--prime-vandal.webp", "menu/maps/ascent-large.jpg",
            "menu/maps/ascent-minimap.png", "kayo_colors/kayo_0.png"};
        for (const auto* path : paths) {
            fs::copy_file(assets / path, folder / fs::path(path).filename(),
                          fs::copy_options::overwrite_existing);
        }
        const D3D11_QUERY_DESC fence_desc{D3D11_QUERY_EVENT, 0};
        Microsoft::WRL::ComPtr<ID3D11Query> fence;
        REQUIRE(SUCCEEDED(rt.device->CreateQuery(&fence_desc, &fence)));
        std::vector<Rml::TextureHandle> loaded;
        uint64_t bytes = 0;
        const auto start = std::chrono::steady_clock::now();
        for (const auto* path : paths) {
            const auto handle = renderer.LoadTexture(dimensions, "/" + fs::path(path).filename().string());
            loaded.push_back(handle);
            auto desc = describe(handle);
            for (unsigned level = 0; level < desc.MipLevels; ++level) {
                bytes += uint64_t(desc.Width) * desc.Height * 4;
                desc.Width = (std::max)(1u, desc.Width / 2);
                desc.Height = (std::max)(1u, desc.Height / 2);
            }
        }
        rt.gpu->End(fence.Get());
        rt.gpu->Flush();
        auto state = rt.gpu->GetData(fence.Get(), nullptr, 0, 0);
        while (state == S_FALSE && std::chrono::steady_clock::now() - start < std::chrono::seconds(5)) {
            std::this_thread::yield();
            state = rt.gpu->GetData(fence.Get(), nullptr, 0, 0);
        }
        REQUIRE(state == S_OK);
        const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
        MESSAGE("Menu texture batch: ", bytes, " bytes, ", elapsed.count(), " ms");
        for (const auto handle : loaded) renderer.ReleaseTexture(handle);
    }
}

TEST_CASE("Loading minimap sits below the left map title without a card")
{
    const auto staged = stage_screens_data("loading-map-layout");
    auto target = make_target(1280, 720);
    av::RmlContext ui(target.device.Get(), target.gpu.Get(), staged);
    auto* document = ui.context().LoadDocument("ui/screens/loading.rml");
    REQUIRE(document);
    auto* title = document->GetElementById("loading-map-title");
    auto* subtitle = document->GetElementById("drill-name");
    auto* map = document->GetElementById("minimap");
    auto* status = document->GetElementById("loading-status");
    REQUIRE(title);
    REQUIRE(subtitle);
    REQUIRE(map);
    REQUIRE(status);
    CHECK(map->GetParentNode() == title->GetParentNode());
    CHECK_FALSE(document->GetElementById("loading-map-card"));
    CHECK_FALSE(document->GetElementById("loading-plan-heading"));
    CHECK_FALSE(document->GetElementById("loading-plan-hint"));
    title->SetInnerRML("ASCENT");
    subtitle->SetInnerRML("A Main Pre-Aim");
    status->SetInnerRML("Loading map");
    document->Show();
    ui.render(1280, 720);
    CHECK_FALSE(map->IsVisible());
    map->RemoveProperty("display");
    for (const auto& dimensions : {Rml::Vector2i(1280, 720), Rml::Vector2i(800, 450)}) {
        ui.render(dimensions.x, dimensions.y);
        const auto title_pos = title->GetAbsoluteOffset(Rml::BoxArea::Border);
        const auto subtitle_pos = subtitle->GetAbsoluteOffset(Rml::BoxArea::Border);
        const auto map_pos = map->GetAbsoluteOffset(Rml::BoxArea::Border);
        const auto map_size = map->GetBox().GetSize(Rml::BoxArea::Border);
        CHECK(map->IsVisible());
        CHECK(map_pos.x == doctest::Approx(title_pos.x));
        CHECK(map_pos.x + map_size.x < dimensions.x * .5f);
        CHECK(map_pos.y >= subtitle_pos.y + subtitle->GetBox().GetSize(Rml::BoxArea::Border).y);
        CHECK(map_size.x == doctest::Approx(map_size.y));
        CHECK(map_size.x > 0.f);
        CHECK(map_pos.y + map_size.y < status->GetAbsoluteOffset(Rml::BoxArea::Border).y);
        CHECK(map->GetProperty<Rml::Colourb>("background-color").alpha == 0);
    }
    if (const char* folder = std::getenv("AIMVAL_LOADING_CAPTURE")) {
        for (const auto& size : {Rml::Vector2i(1280, 720), Rml::Vector2i(1920, 1080), Rml::Vector2i(2560, 1440)}) {
            D3D11_TEXTURE2D_DESC td{UINT(size.x), UINT(size.y), 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
            Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
            Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
            REQUIRE(SUCCEEDED(target.device->CreateTexture2D(&td, nullptr, &texture)));
            REQUIRE(SUCCEEDED(target.device->CreateRenderTargetView(texture.Get(), nullptr, &rtv)));
            const float clear[4]{0.06f, 0.08f, 0.12f, 1};
            target.gpu->ClearRenderTargetView(rtv.Get(), clear);
            target.gpu->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
            // A solid square shows the space the map takes.
            map->SetProperty("background-color", "#3a4a5c");
            ui.render(size.x, size.y);
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
            REQUIRE(SUCCEEDED(target.device->CreateTexture2D(&desc, nullptr, &staging)));
            target.gpu->CopyResource(staging.Get(), texture.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            REQUIRE(SUCCEEDED(target.gpu->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
            const auto path = (fs::path(folder) / std::format("loading-{}p.png", size.y)).string();
            CHECK(stbi_write_png(path.c_str(), size.x, size.y, 4, mapped.pData, int(mapped.RowPitch)) != 0);
            target.gpu->Unmap(staging.Get(), 0);
        }
    }
    document->Close();
}

TEST_CASE("Lab results lay out replay beside rank records on wide screens")
{
    const auto staged = stage_screens_data("lab-replay-layout");
    auto target = make_target(1280, 720);
    av::RmlContext ui(target.device.Get(), target.gpu.Get(), staged);
    auto* document = ui.context().LoadDocument("ui/screens/results.rml");
    REQUIRE(document);
    auto* records = document->GetElementById("recap-records");
    auto* replay = document->GetElementById("replay-panel");
    REQUIRE(records);
    REQUIRE(replay);
    document->Show();
    ui.render(1280, 720);
    CHECK_FALSE(replay->IsVisible());
    const auto closed_width = records->GetBox().GetSize(Rml::BoxArea::Border).x;

    replay->SetClass("is-hidden", false);
    ui.render(1280, 720);
    const auto wide_records = records->GetAbsoluteOffset(Rml::BoxArea::Border);
    const auto wide_replay = replay->GetAbsoluteOffset(Rml::BoxArea::Border);
    const auto open_width = records->GetBox().GetSize(Rml::BoxArea::Border).x;
    CHECK(open_width < closed_width);
    CHECK(open_width == doctest::Approx(replay->GetBox().GetSize(Rml::BoxArea::Border).x));
    CHECK(wide_replay.x > wide_records.x + open_width);
    CHECK(wide_replay.y == doctest::Approx(wide_records.y));

    ui.render(700, 720);
    const auto narrow_records = records->GetAbsoluteOffset(Rml::BoxArea::Border);
    const auto narrow_replay = replay->GetAbsoluteOffset(Rml::BoxArea::Border);
    CHECK(narrow_replay.x == doctest::Approx(narrow_records.x));
    CHECK(narrow_replay.y > narrow_records.y);
    document->Close();
}

TEST_CASE("Lab pause menu preserves actions, layout and keyboard interaction")
{
    const auto staged = stage_screens_data("lab-pause-states");
    auto target = make_target(1280, 720);
    av::RmlContext ui(target.device.Get(), target.gpu.Get(), staged);
    const auto& emerald = aimval::resolve_theme("Emerald", true);
    ui.set_asset_filter([&](std::string_view name, std::string content) {
        return aimval::themed_asset(name, std::move(content), emerald);
    });
    auto& context = ui.context();
    auto* screen = context.LoadDocument("ui/screens/pause.rml");
    REQUIRE(screen);
    screen->Show();
    ui.render(1280, 720);
    auto* panel = screen->QuerySelector(".pause-panel");
    auto* resume = screen->GetElementById("btn-resume");
    auto* settings = screen->GetElementById("btn-settings");
    auto* leave = screen->GetElementById("btn-leave");
    auto* change_skin = screen->GetElementById("btn-change-skin");
    REQUIRE(panel);
    REQUIRE(resume);
    REQUIRE(settings);
    REQUIRE(leave);
    REQUIRE(change_skin);
    const auto panel_size = panel->GetBox().GetSize(Rml::BoxArea::Border);
    CHECK(panel_size.x == doctest::Approx(392.f));
    CHECK(panel_size.y <= 720.f);
    CHECK(resume->GetBox().GetSize(Rml::BoxArea::Border).y == doctest::Approx(54.f));
    CHECK(resume->GetBox().GetSize(Rml::BoxArea::Border).x == settings->GetBox().GetSize(Rml::BoxArea::Border).x);
    CHECK(settings->GetAbsoluteOffset(Rml::BoxArea::Border).y > resume->GetAbsoluteOffset(Rml::BoxArea::Border).y);
    CHECK(leave->GetAbsoluteOffset(Rml::BoxArea::Border).y > settings->GetAbsoluteOffset(Rml::BoxArea::Border).y);
    CHECK(resume->GetAttribute<Rml::String>("action", {}) == "resume");
    CHECK(settings->GetAttribute<Rml::String>("action", {}) == "settings");
    CHECK(leave->GetAttribute<Rml::String>("action", {}) == "leave");
    const auto* transition = resume->GetProperty("transition");
    REQUIRE(transition);
    REQUIRE(transition->value.GetType() == Rml::Variant::TRANSITIONLIST);
    const auto& animated = transition->value.GetReference<Rml::TransitionList>();
    REQUIRE_FALSE(animated.transitions.empty());
    CHECK(animated.transitions.front().duration == doctest::Approx(0.16f));
    resume->SetProperty("transition", "none");
    change_skin->SetProperty("transition", "none");
    const auto idle = resume->GetProperty<Rml::Colourb>("background-color");
    const auto offset = resume->GetAbsoluteOffset(Rml::BoxArea::Border);
    context.ProcessMouseMove(int(offset.x + 40), int(offset.y + 20), 0);
    ui.render(1280, 720);
    CHECK(resume->IsPseudoClassSet("hover"));
    CHECK(resume->GetProperty<Rml::Colourb>("background-color") != idle);
    context.ProcessMouseButtonDown(0, 0);
    ui.render(1280, 720);
    CHECK(resume->IsPseudoClassSet("active"));
    context.ProcessMouseButtonUp(0, 0);
    context.ProcessMouseMove(0, 0, 0);
    context.ProcessKeyDown(Rml::Input::KI_TAB, 0);
    ui.render(1280, 720);
    CHECK(change_skin->IsPseudoClassSet("focus-visible"));
    CHECK(change_skin->GetProperty<Rml::Colourb>("border-top-color") == Rml::Colourb(93, 222, 137, 255));
    screen->Close();
}
