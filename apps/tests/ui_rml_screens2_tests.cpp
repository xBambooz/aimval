#include "av/core/json.hpp"
#include "av/sim/buy_menu.hpp"
#include "av/ui/rml_context.hpp"
#include "collection_catalog.hpp"
#include "combat_report.hpp"
#include "crosshair.hpp"
#include "equipment_icons.hpp"
#include "duel_preview.hpp"
#include "i18n.hpp"
#include "sens_tools.hpp"
#include "ui_preferences.hpp"
#include "valorant_preview.hpp"
#include "../../game/services/workshop.hpp"

#include <RmlUi/Core.h>
#include <doctest/doctest.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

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
    for (const auto code : {"pt-BR", "ru"}) {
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

    const auto preview = aimval::preview_valorant_import({riot, keys}, initial, false);
    REQUIRE(preview.changed);
    CHECK(preview.next.sensitivity == doctest::Approx(0.35));
    CHECK(preview.next.ads == doctest::Approx(0.85));
    CHECK(preview.next.binds.at("jump") == nlohmann::json({32, 256}));
    CHECK(preview.diffs.size() >= 3);
    CHECK_FALSE(aimval::has_import_backup(settings_path));

    aimval::apply_valorant_import(settings_path, initial, preview.next);
    REQUIRE(aimval::has_import_backup(settings_path));
    const auto after_apply = aimval::load_player_settings(settings_path, initial);
    CHECK(after_apply.sensitivity == doctest::Approx(0.35));
    CHECK(after_apply.ads == doctest::Approx(0.85));

    const auto restored = aimval::undo_valorant_import(settings_path, initial);
    CHECK(restored.sensitivity == doctest::Approx(0.5));
    CHECK(restored.ads == doctest::Approx(1.0));
    CHECK(restored.binds.at("jump") == nlohmann::json({32}));
    CHECK_FALSE(aimval::has_import_backup(settings_path));
    const auto reloaded = aimval::load_player_settings(settings_path, initial);
    CHECK(reloaded.sensitivity == doctest::Approx(0.5));
}

TEST_CASE("Local VALORANT crosshair picker reads every saved profile per account without writing")
{
    const auto root = fs::path(AV_TEST_SCRATCH) / "local-crosshair-profiles";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const auto account_a = root / "account-a" / "Windows";
    const auto account_b = root / "account-b" / "Windows";
    fs::create_directories(account_a);
    fs::create_directories(account_b);
    fs::create_directories(root / "account-empty" / "Windows");
    const auto ini_a = account_a / "RiotUserSettings.ini";
    const auto ini_b = account_b / "RiotUserSettings.ini";
    {
        std::ofstream out(ini_a, std::ios::binary);
        out << "[Settings]\n"
               "EAresStringSettingName::SavedCrosshairProfileData="
               "{\"profiles\":["
               "{\"profileName\":\"Alpha\",\"primary\":{\"bHasOutline\":true,"
               "\"innerLines\":{\"bShowLines\":true,\"lineLength\":4}}},"
               "{\"profileName\":\"Beta\",\"primary\":{\"innerLines\":"
               "{\"bShowLines\":true,\"lineLength\":7}}}],"
               "\"currentProfile\":1}\n";
    }
    {
        std::ofstream out(ini_b, std::ios::binary);
        out << "[Settings]\n"
               "EAresStringSettingName::SavedCrosshairProfileData="
               "{\"profiles\":[{\"profileName\":\"Gamma\",\"primary\":{\"color\":"
               "{\"r\":18,\"g\":201,\"b\":255},\"innerLines\":{\"bShowLines\":true,"
               "\"lineLength\":2}}}],\"currentProfile\":0}\n";
    }
    const auto read_a = [&] {
        std::ifstream in(ini_a, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    };
    const auto before = read_a();
    const auto profiles = aimval::read_local_crosshair_profiles(root);
    REQUIRE(profiles.size() == 3);
    std::vector<std::string> names;
    std::vector<std::string> accounts;
    for (const auto& entry : profiles) {
        names.push_back(entry.profile.name);
        accounts.push_back(entry.account);
    }
    CHECK(std::ranges::find(names, "Alpha") != names.end());
    CHECK(std::ranges::find(names, "Beta") != names.end());
    CHECK(std::ranges::find(names, "Gamma") != names.end());
    CHECK(std::ranges::find(accounts, "account-a") != accounts.end());
    CHECK(std::ranges::find(accounts, "account-b") != accounts.end());
    for (const auto& entry : profiles) {
        CAPTURE(entry.account);
        CAPTURE(entry.profile.name);
        if (entry.profile.name == "Alpha") {
            CHECK(entry.account == "account-a");
            CHECK_FALSE(entry.profile.active);
            CHECK(entry.profile.crosshair.at("innerLength").get<int>() == 4);
            CHECK(entry.profile.crosshair.at("outlines").get<bool>());
        } else if (entry.profile.name == "Beta") {
            CHECK(entry.account == "account-a");
            CHECK(entry.profile.active);
            CHECK(entry.profile.crosshair.at("innerLength").get<int>() == 7);
        } else if (entry.profile.name == "Gamma") {
            CHECK(entry.account == "account-b");
            CHECK(entry.profile.active);
            CHECK(entry.profile.crosshair.at("color").get<std::string>() == "#12c9ff");
        }
    }
    CHECK(read_a() == before);
    CHECK(aimval::read_local_crosshair_profiles(root / "missing").empty());
    CHECK(aimval::read_local_crosshair_profiles({}).empty());
}

TEST_CASE("Local VALORANT crosshair picker only returns the current account")
{
    const auto root = fs::path(AV_TEST_SCRATCH) / "local-crosshair-current-account";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const std::string current = "3875be5d-1111-2222-3333-444444444444";
    const std::string other = "aaaaaaaa-1111-2222-3333-444444444444";
    const auto write_profile = [&](const std::string& folder, const char* name) {
        const auto windows = root / folder / "Windows";
        fs::create_directories(windows);
        std::ofstream(windows / "RiotUserSettings.ini", std::ios::binary)
            << "[Settings]\n"
               "EAresStringSettingName::SavedCrosshairProfileData="
               "{\"profiles\":[{\"profileName\":\"" << name <<
               "\",\"primary\":{\"innerLines\":{\"bShowLines\":true,\"lineLength\":5}}}],"
               "\"currentProfile\":0}\n";
    };
    write_profile(current + "-na", "Current");
    write_profile(other + "-na", "Other");
    write_profile("Ryan-PC-0123456789-na", "Machine");
    fs::create_directories(root / "WindowsClient");
    std::ofstream(root / "WindowsClient" / "RiotLocalMachine.ini", std::ios::binary)
        << "[UserInfo]\nLastKnownUser=" << current << "\n";

    const auto profiles = aimval::read_local_crosshair_profiles(root);
    REQUIRE(profiles.size() == 1);
    CHECK(profiles.front().profile.name == "Current");
    CHECK(profiles.front().account == current + "-na");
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
    CHECK(catalog.agents.size() == 6);
    for (const char* id : {"jett", "neon", "chamber", "reyna", "iso", "raze"}) {
        CHECK(catalog.find_agent(id) != nullptr);
    }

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
    aimval::save_ui_preferences(prefs_path, prefs);

    const auto loaded = aimval::load_ui_preferences(prefs_path);
    CHECK(loaded.language == "ko");
    CHECK(loaded.sfx_volume == doctest::Approx(0.65f));
    CHECK(loaded.agent == "chamber");
    CHECK(loaded.equipped_skin("vandal") == "prelude-chaos-vandal-green");
    CHECK(loaded.equipped_skin("melee") == "kuronami");
}

TEST_CASE("Iso and Reyna survive a UI preferences reload")
{
    const auto prefs_path = aimval::ui_preferences_path(
        fs::path(AV_TEST_SCRATCH) / "prefs-agents" / "settings.json");
    std::error_code ignored;
    fs::remove(prefs_path, ignored);
    for (const std::string agent : {"jett", "neon", "chamber", "reyna", "iso", "raze"}) {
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
    aimval::save_ui_preferences(path, prefs);
    auto loaded = aimval::load_ui_preferences(path);
    CHECK(loaded.language == "ko");
    CHECK(loaded.equipped_skin("vandal") == "example");
    CHECK(av::workshop::equipped_buddy(first, loaded.buddy_selections, "vandal") == "immortal");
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

TEST_CASE("Collection catalog hides registry skins whose local pack is missing")
{
    const auto temp_root = fs::path(AV_TEST_SCRATCH) / "collection-missing-pack";
    std::error_code ignored;
    fs::remove_all(temp_root, ignored);
    const auto data_dir = temp_root / "data";
    fs::create_directories(data_dir / "skins");
    fs::create_directories(temp_root / "content" / "viewmodels");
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
        }]
    })";
    const auto catalog = aimval::CollectionCatalog::load(data_dir);
    const auto* vandal = catalog.find_weapon("vandal");
    REQUIRE(vandal);
    CHECK_FALSE(std::ranges::any_of(
        vandal->skins, [](const aimval::SkinItem& s) { return s.id == "missing-skin-standard"; }));
    CHECK(std::ranges::any_of(
        vandal->skins, [](const aimval::SkinItem& s) { return s.id == "missing-skin-blue"; }));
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
            auto* el = doc->GetElementById(id);
            REQUIRE(el);
        }
        doc->Close();
    };

    verify_doc("ui/screens/settings.rml", {"settings-title", "st-tabs", "st-body", "nav-back"});
    verify_doc("ui/screens/collection.rml",
               {"col-title", "col-preview", "col-info", "col-tabs", "col-tiles"});
    verify_doc("ui/screens/agent_picker.rml", {"ap-title", "ap-close", "ap-list", "ap-hint"});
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
        picker->Close();
    }
    verify_doc("ui/screens/lobby.rml", {"brand-title", "nav-collection", "nav-settings",
                                        "ml-scene", "ml-scene-head",
                                        "ml-stats-scrim"});
    verify_doc("ui/screens/pause.rml", {"pause-title", "btn-agent", "btn-settings"});
    verify_doc("ui/screens/match_overlay.rml",
               {"match-overlay-title", "btn-overlay-resume", "btn-overlay-settings",
                "btn-overlay-leave", "overlay-map-controls", "overlay-map", "btn-overlay-map"});
    verify_doc("ui/screens/buy_menu.rml", {"buy-stage"});
    {
        auto* overlay = ui.context().LoadDocument("ui/screens/match_overlay.rml");
        REQUIRE(overlay);
        overlay->Show();
        ui.render(1280, 720);
        auto* resume = overlay->GetElementById("btn-overlay-resume");
        auto* settings = overlay->GetElementById("btn-overlay-settings");
        auto* leave = overlay->GetElementById("btn-overlay-leave");
        auto* switch_map = overlay->GetElementById("btn-overlay-map");
        REQUIRE(resume);
        REQUIRE(settings);
        REQUIRE(leave);
        REQUIRE(switch_map);
        CHECK(resume->GetAttribute<Rml::String>("action", {}) == "overlay-resume");
        CHECK(settings->GetAttribute<Rml::String>("action", {}) == "overlay-settings");
        CHECK(leave->GetAttribute<Rml::String>("action", {}) == "overlay-leave");
        CHECK(switch_map->GetAttribute<Rml::String>("action", {}) == "overlay-map");
        CHECK(switch_map->GetInnerRML() == "Switch map");
        const auto height = resume->GetBox().GetSize(Rml::BoxArea::Border).y;
        CHECK(settings->GetBox().GetSize(Rml::BoxArea::Border).y == height);
        CHECK(leave->GetBox().GetSize(Rml::BoxArea::Border).y == height);
        CHECK(switch_map->GetBox().GetSize(Rml::BoxArea::Border).y == height);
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
    CHECK(report.killer_agent_id == "kayo");
    CHECK(report.killer_agent_name == "KAY/O");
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
    CHECK(aimval::combat_report_agent_texture("kayo") == "/ui/hud/combat_report/agent_kayo.png");
    CHECK(aimval::combat_report_agent_texture("kayo", 3) == "/ui/kayo_colors/kayo_3.png");
    CHECK(aimval::combat_report_agent_texture("kayo", 9) == "/ui/hud/combat_report/agent_kayo.png");
    CHECK(aimval::combat_report_agent_texture("unknown").empty());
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

TEST_CASE("combat report maps every supported agent to an available portrait")
{
    const auto* assets = std::getenv("AIMVAL_ASSETS");
    for (const std::string_view id : {"kayo", "grenadier", "astra", "bot", "breach", "brimstone",
             "chamber", "clove", "cypher", "deadlock", "fade", "gekko", "harbor", "iso", "jett",
             "killjoy", "miks", "neon", "omen", "phoenix", "raze", "reyna", "sage", "skye", "sova",
             "tejo", "veto", "viper", "vyse", "waylay", "yoru"}) {
        const auto icon = aimval::combat_report_agent_texture(id);
        CAPTURE(id);
        CAPTURE(icon);
        CHECK_FALSE(icon.empty());
        if (assets && *assets && !icon.empty()) {
            CHECK(fs::is_regular_file(fs::path(assets) / icon.substr(1)));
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
    CHECK(prop_in(panel, "width") == px(L.at("hudWidth").get<int>()));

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

TEST_CASE("settings and crosshair page reveals use the theme timing")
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

    // port: app/theme-esports.css es-lobby-fade 120ms linear both @ e2f5531.
    auto* shell = settings->QuerySelector(".st-shell");
    REQUIRE(shell);
    const auto* shell_animation = animation_of(shell);
    REQUIRE(shell_animation);
    REQUIRE_FALSE(shell_animation->empty());
    CHECK(shell_animation->front().name == "st-view-in");
    CHECK(shell_animation->front().duration == doctest::Approx(0.12f));

    // A category change mounts the page body with the same fade.
    auto* body = settings->GetElementById("st-body");
    REQUIRE(body);
    body->SetInnerRML(
        "<div class='st-page st-enter'><button class='es-control st-tab'>General</button></div>");
    ui.render(1280, 720);
    auto* page = settings->QuerySelector(".st-page");
    REQUIRE(page);
    const auto* page_animation = animation_of(page);
    REQUIRE(page_animation);
    REQUIRE_FALSE(page_animation->empty());
    CHECK(page_animation->front().name == "st-page-in");
    CHECK(page_animation->front().duration == doctest::Approx(0.12f));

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

    // port: app/theme-esports.css .es-tool-in 0.32s and .es-tool-shade 0.2s @ e2f5531.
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
    CHECK(panel_animation->front().duration == doctest::Approx(0.32f));

    const auto* shade_animation = animation_of(import);
    REQUIRE(shade_animation);
    REQUIRE_FALSE(shade_animation->empty());
    CHECK(shade_animation->front().name == "vi-shade-in");
    CHECK(shade_animation->front().duration == doctest::Approx(0.2f));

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
