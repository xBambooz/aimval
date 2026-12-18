#include "ui_preferences.hpp"

#include "i18n.hpp"
#include "av/core/json.hpp"
#include "../services/workshop.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <system_error>

namespace aimval {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

json clean_buddy_selections(const json& input)
{
    json result = json::object();
    if (!input.is_object()) return result;
    for (const auto& [account, weapons] : input.items()) {
        if (account.empty() || !weapons.is_object()) continue;
        av::workshop::WorkshopSession session{};
        session.account_id = account;
        session.buddies = {{"immortal", 1, 0}, {"radiant", 1, 0}};
        for (const auto& [weapon, id] : weapons.items()) {
            if (id.is_string()) {
                av::workshop::equip_buddy(session, result, weapon, id.get_ref<const std::string&>(), false);
            }
        }
    }
    return result;
}

std::string normalize_agent(std::string_view agent)
{
    if (agent == "jett" || agent == "neon" || agent == "chamber" || agent == "reyna" ||
        agent == "iso" || agent == "raze") {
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
        {"autoRestartOnDeath", prefs.auto_restart_on_death},
        {"autoRestartOnWin", prefs.auto_restart_on_win},
        {"skins", std::move(skins)},
        {"buddy_selections", clean_buddy_selections(prefs.buddy_selections)},
    };
    fs::create_directories(path.parent_path());
    auto temp = path;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    try {
        std::ofstream stream(temp, std::ios::binary);
        stream << doc.dump(2) << '\n';
        stream.close();
        if (!stream) {
            throw std::runtime_error("Cannot write AimVal UI preferences");
        }
        if (!MoveFileExW(temp.c_str(), path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            throw std::system_error(GetLastError(), std::system_category(),
                                    "Cannot replace AimVal UI preferences");
        }
    } catch (...) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw;
    }
}

}
