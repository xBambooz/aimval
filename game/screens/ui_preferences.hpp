#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <nlohmann/json.hpp>

namespace aimval {

struct UiPreferences {
    std::string language{"en"};
    float sfx_volume{1.0f};
    std::string agent{"jett"};
    std::string theme{"AimVal Red"};
    std::string crosshair_background{"range"};
    bool hide_startup_import{false};
    bool auto_restart_on_death{false};
    bool auto_restart_on_win{false};
    nlohmann::json buddy_selections = nlohmann::json::object();
    std::map<std::string, std::string, std::less<>> skins{
        {"vandal", "default-vandal"},
        {"phantom", "default"},
        {"sheriff", "default"},
        {"guardian", "default"},
        {"operator", "default"},
        {"ghost", "default"},
        {"melee", "default"},
    };

    [[nodiscard]] bool should_auto_restart(bool saved, bool playlist, bool player_died) const {
        return saved && !playlist && (player_died ? auto_restart_on_death : auto_restart_on_win);
    }

    [[nodiscard]] std::string equipped_skin(std::string_view weapon) const;
    void equip_skin(std::string_view weapon, std::string_view skin_id);
};

std::filesystem::path ui_preferences_path(const std::filesystem::path& settings_path);
UiPreferences load_ui_preferences(const std::filesystem::path& path);
void save_ui_preferences(const std::filesystem::path& path, const UiPreferences& prefs);

}
