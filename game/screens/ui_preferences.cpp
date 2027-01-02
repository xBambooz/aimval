#include "ui_preferences.hpp"

#include "i18n.hpp"
#include "av/core/json.hpp"
#include "../services/player_settings.hpp"
#include "../services/workshop.hpp"

#include <algorithm>
#include <cmath>

namespace aimval {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

json clean_buddy_selections(const json& input)
{
    return av::workshop::clean_buddy_selections(input);
}

std::string normalize_agent(std::string_view agent)
{
    if (agent == "jett" || agent == "neon" || agent == "chamber" || agent == "reyna" ||
        agent == "iso" || agent == "raze" || agent == "hush") {
        return std::string(agent);
    }
    return "jett";
}

}

std::string UiPreferences::equipped_skin(std::string_view weapon) const
{
    if (const auto it = skins.find(weapon); it != skins.end() && !it->second.empty()) {
        return it->second;
    }
    return weapon == "vandal" ? "default-vandal" : "default";
}

void UiPreferences::equip_skin(std::string_view weapon, std::string_view skin_id)
{
    if (!weapon.empty() && !skin_id.empty()) {
        skins[std::string(weapon)] = std::string(skin_id);
    }
}

fs::path ui_preferences_path(const fs::path& settings_path)
{
    if (settings_path.empty()) {
        return {};
    }
    auto copy = settings_path;
    return copy.replace_extension(".ui.json");
}

UiPreferences load_ui_preferences(const fs::path& path)
{
    UiPreferences prefs;
    if (path.empty() || !fs::exists(path)) {
        return prefs;
    }
    try {
        const auto doc = av::read_json(path);
        if (!doc.is_object()) {
            return prefs;
        }
        if (const auto it = doc.find("language"); it != doc.end() && it->is_string()) {
            prefs.language = normalize_locale(it->get<std::string>());
        }
        if (const auto it = doc.find("sfxVolume"); it != doc.end() && it->is_number()) {
            const float value = it->get<float>();
            if (std::isfinite(value)) {
                prefs.sfx_volume = std::clamp(value, 0.0f, 1.0f);
            }
        }
        if (const auto it = doc.find("theme"); it != doc.end() && it->is_string()) {
            prefs.theme = it->get<std::string>();
        }
        if (const auto it = doc.find("crosshairBackground"); it != doc.end() && it->is_string()) {
            prefs.crosshair_background = it->get<std::string>();
        }
        if (const auto it = doc.find("agent"); it != doc.end() && it->is_string()) {
            prefs.agent = normalize_agent(it->get<std::string>());
        }
        if (const auto it = doc.find("hideStartupImport"); it != doc.end() && it->is_boolean()) {
            prefs.hide_startup_import = it->get<bool>();
        }
        if (const auto it = doc.find("autoRestartOnDeath"); it != doc.end() && it->is_boolean()) {
            prefs.auto_restart_on_death = it->get<bool>();
        }
        if (const auto it = doc.find("autoRestartOnWin"); it != doc.end() && it->is_boolean()) {
            prefs.auto_restart_on_win = it->get<bool>();
        }
        if (const auto it = doc.find("skins"); it != doc.end() && it->is_object()) {
            for (const auto& [weapon, skin] : it->items()) {
                if (skin.is_string() && !skin.get<std::string>().empty()) {
                    prefs.skins[weapon] = skin.get<std::string>();
                }
            }
        }
        if (const auto it = doc.find("buddy_selections"); it != doc.end()) {
            prefs.buddy_selections = clean_buddy_selections(*it);
        }
    } catch (const std::exception&) {
        return UiPreferences{};
    }
    return prefs;
}

void save_ui_preferences(const fs::path& path, const UiPreferences& prefs)
{
    if (path.empty()) {
        return;
    }
    json skins = json::object();
    for (const auto& [weapon, skin] : prefs.skins) {
        skins[weapon] = skin;
    }
    const json doc{
        {"language", normalize_locale(prefs.language)}, {"hideStartupImport", prefs.hide_startup_import},
        {"sfxVolume", std::clamp(prefs.sfx_volume, 0.0f, 1.0f)},
        {"agent", normalize_agent(prefs.agent)},
        {"theme", prefs.theme},
        {"crosshairBackground", prefs.crosshair_background},
        {"autoRestartOnDeath", prefs.auto_restart_on_death},
        {"autoRestartOnWin", prefs.auto_restart_on_win},
        {"skins", std::move(skins)},
        {"buddy_selections", clean_buddy_selections(prefs.buddy_selections)},
    };
    save_player_json(path, doc);
}

}
