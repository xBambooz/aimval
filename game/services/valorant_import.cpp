#include "valorant_import.hpp"
#include "av/input/raw_input.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "av/platform/valorant_running.hpp"
#ifndef _WIN32
#include "av/platform/sdl_keys.hpp"
#include <SDL3/SDL_keyboard.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <cwctype>
#include <memory>
#include <map>
#include <set>
#include <sstream>
#include <string>

namespace aimval {
namespace fs = std::filesystem;
using nlohmann::json;
namespace {

std::string trim(const std::string& text)
{
    const auto start = text.find_first_not_of(" \t\r\n");
    return start == std::string::npos ? "" :
        text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1);
}

// Port: open-aim app/valorant-import.js:10-27,110-135 @f74986c.
std::map<std::string, std::string> read_ini(const std::string& text)
{
    std::istringstream input(text);
    std::map<std::string, std::string> values;
    std::string section;
    for (std::string line; std::getline(input, line);) {
        line = trim(line);
        if (line.empty() || line.front() == ';' || line.front() == '#') {
            continue;
        }
        if (line.starts_with('[') && line.ends_with(']')) {
            section = line.substr(1, line.size() - 2);
        } else if (const auto equal = line.find('='); equal != std::string::npos) {
            values[section + ":" + trim(line.substr(0, equal))] = trim(line.substr(equal + 1));
        }
    }
    return values;
}

struct Field {
    const char* from;
    const char* to;
    double max = 0;
};

void fields(const json& source, json& target, std::initializer_list<Field> list,
            const std::string& prefix = "")
{
    for (const auto& field : list) {
        const auto value = source.find(field.from);
        if (value == source.end()) {
            continue;
        }
        if ((!field.max && value->is_boolean()) ||
            (field.max && value->is_number() && *value >= 0 && *value <= field.max)) {
            target[prefix + field.to] = *value;
        }
    }
}

void put_color(const json& source, json& target, const std::string& key, const char* normal,
               const char* custom, const char* use_custom)
{
    const auto rgb = source.value(source.value(use_custom, false) ? custom : normal,
                                  json::object());
    for (const char* channel : {"r", "g", "b"}) {
        if (!rgb.contains(channel) || !rgb[channel].is_number_integer() ||
            rgb[channel] < 0 || rgb[channel] > 255) {
            return;
        }
    }
    char hex[8];
    std::snprintf(hex, sizeof(hex), "#%02x%02x%02x", rgb["r"].get<unsigned>(),
                  rgb["g"].get<unsigned>(), rgb["b"].get<unsigned>());
    target[key + "ColorIndex"] = 8;
    target[key + "Color"] = hex;
}

void primary(const json& source, json& target)
{
    json color = json::object();
    put_color(source, color, "", "color", "colorCustom", "bUseCustomColor");
    if (!color.empty()) {
        target["colorIndex"] = color["ColorIndex"];
        target["color"] = color["Color"];
    }
    fields(source, target, {{"bHasOutline", "outlines"}, {"outlineThickness", "outlineThickness", 6},
        {"outlineOpacity", "outlineOpacity", 1}, {"bDisplayCenterDot", "centerDot"},
        {"centerDotSize", "centerDotThickness", 6}, {"centerDotOpacity", "centerDotOpacity", 1},
        {"bFixMinErrorAcrossWeapons", "overrideErrorOffset"},
        {"bFadeCrosshairWithFiringError", "fadeWithFiringError"},
        {"bShowSpectatedPlayerCrosshair", "showSpectatedCrosshair"}});
    for (const std::string name : {"inner", "outer"}) {
        const auto lines = source.find(name + "Lines");
        if (lines == source.end() || !lines->is_object()) {
            continue;
        }
        const auto length = name == "inner" ? 20. : 10.;
        fields(*lines, target, {{"bShowLines", "Lines"}, {"lineThickness", "Thickness", 10},
            {"lineLength", "Length", length}, {"lineLengthVertical", "VerticalLength", length},
            {"bAllowVertScaling", "VerticalSeparate"}, {"lineOffset", "Offset", length == 20 ? 20. : 40.},
            {"opacity", "Opacity", 1}, {"bShowMovementError", "MovementError"},
            {"bShowShootingError", "FiringError"}, {"movementErrorScale", "MovementErrorScale", 3},
            {"firingErrorScale", "FiringErrorScale", 3}}, name);
    }
}

// Port: open-aim app/valorant-import-ui.js:140-155 @e2f5531. A partial bindings file
// keeps the other slot, and a moved key leaves the action that held it.
void bind_key(PlayerSettings& settings, const std::string& action, unsigned slot, unsigned code)
{
    auto& pair = settings.binds[action];
    if (!pair.is_array()) {
        pair = json::array();
    }
    pair[slot] = code;
    for (auto& value : pair) {
        if (value.is_null()) {
            value = 0;
        }
    }
    if (!code) {
        return;
    }
    for (auto& [other, keys] : settings.binds.items()) {
        if (other == action || other == "exit" || !keys.is_array()) {
            continue;
        }
        for (auto& value : keys) {
            if (value == code) {
                value = 0;
            }
        }
    }
}

// Port: open-aim app/valorant-import.js:28-61 @e2f5531.
nlohmann::json crosshair(const json& profile)
{
    if (!profile.at("primary").is_object()) {
        throw std::runtime_error("Invalid primary crosshair");
    }
    json value = json::object();
    primary(profile.at("primary"), value);
    fields(profile, value, {{"bUsePrimaryCrosshairForADS", "adsUsePrimary"},
                            {"bUseCustomCrosshairOnAllPrimary", "primaryOnShotguns"},
                            {"bUseAdvancedOptions", "advancedOptions"}});
    if (profile.contains("aDS") && profile["aDS"].is_object()) {
        value["ads"] = json::object();
        primary(profile["aDS"], value["ads"]);
    }
    if (profile.contains("sniper") && profile["sniper"].is_object()) {
        const auto& sniper = profile["sniper"];
        put_color(sniper, value, "sniper", "centerDotColor", "centerDotColorCustom",
                  "bUseCustomCenterDotColor");
        fields(sniper, value, {{"bDisplayCenterDot", "sniperCenterDot"},
            {"centerDotSize", "sniperDotThickness", 4}, {"centerDotOpacity", "sniperDotOpacity", 1}});
    }
    return value;
}

// Port: open-aim app/valorant-import.js:128-136 @e2f5531.
bool crosshair_profiles(const std::string& raw, ValorantImport& result)
{
    try {
        auto doc = json::parse(raw);
        if (doc.is_string()) {
            doc = json::parse(doc.get<std::string>());
        }
        const auto& profiles = doc.at("profiles");
        if (!profiles.is_array()) throw std::runtime_error("Invalid crosshair profiles");
        if (profiles.empty()) return true;
        const auto& current = doc.at("currentProfile");
        if (!current.is_number_integer() || current < 0 || current >= profiles.size()) {
            throw std::runtime_error("Invalid crosshair profile");
        }
        for (std::size_t i = 0; i < profiles.size(); ++i) {
            try {
                auto name = profiles[i].value("profileName", std::string{});
                if (name.empty()) {
                    name = "Profile " + std::to_string(i + 1);
                }
                result.profiles.push_back({std::move(name), crosshair(profiles[i]),
                                           current == i});
            } catch (const std::exception&) {
                result.warnings.push_back("Skipped an invalid crosshair profile.");
            }
        }
        return !result.profiles.empty();
    } catch (const std::exception&) {
        result.warnings.push_back("Crosshair profiles could not be read; kept your crosshair.");
        return false;
    }
}

class Ini {
public:
    explicit Ini(const std::string& text) : values_(read_ini(text)) {}

    std::optional<std::string> read(const std::string& key)
    {
        const auto it = values_.find(key);
        if (it == values_.end()) {
            return std::nullopt;
        }
        used_.insert(key);
        return it->second;
    }

    std::optional<std::string> setting(const std::string& key)
    {
        for (const std::string type : {"Float", "Bool", "Int", "String"}) {
            if (auto value = read("Settings:EAres" + type + "SettingName::" + key)) {
                return value;
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] int unused() const { return static_cast<int>(values_.size() - used_.size()); }

private:
    std::map<std::string, std::string> values_;
    std::set<std::string> used_;
};

std::optional<bool> parse_bool(std::string value)
{
    std::ranges::transform(value, value.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (value == "true") return true;
    if (value == "false") return false;
    return std::nullopt;
}

std::optional<double> parse_number(const std::string& raw)
{
    char* end{};
    const auto value = std::strtod(raw.c_str(), &end);
    if (raw.empty() || end != raw.c_str() + raw.size() || !std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

void number(const std::optional<std::string>& raw, const char* label, double min, double max,
            ValorantImport& result, std::function<double(double)> round,
            std::function<void(PlayerSettings&, double)> apply)
{
    if (!raw) {
        return;
    }
    const auto value = parse_number(*raw);
    // The game stores 32-bit floats (1.20000005 for 1.2), so allow that rounding noise.
    if (!value || *value < min - 1e-4 || *value > max + 1e-4) {
        result.warnings.push_back(std::string(label) + ": unsupported value; kept your setting.");
        return;
    }
    const double converted = round ? round(*value) : *value;
    result.changes.push_back({label, std::format("{}", converted),
                              [apply, converted](PlayerSettings& s) { apply(s, converted); }});
}

void boolean(const std::optional<std::string>& raw, const char* label, const char* on,
             const char* off, ValorantImport& result,
             std::function<void(PlayerSettings&, bool)> apply)
{
    if (!raw) {
        return;
    }
    const auto value = parse_bool(*raw);
    if (!value) {
        result.warnings.push_back(std::string(label) + ": invalid boolean; kept your setting.");
        return;
    }
    result.changes.push_back({label, *value ? on : off,
                              [apply, flag = *value](PlayerSettings& s) { apply(s, flag); }});
}

// Port: open-aim app/valorant-import.js:111-139 @e2f5531.
void riot_settings(const std::string& text, bool local_profile, ValorantImport& result)
{
    Ini ini(text);
    const auto thousandths = [](double v) { return std::round(v * 1000) / 1000; };
    const auto mouse_float = [&](const char* key) -> std::optional<std::string> {
        auto value = ini.read(std::string("Settings:EAresFloatSettingName::") + key);
        if (value) return value;
        // A wrong-typed setting is malformed and should never trigger the default.
        return ini.setting(key) ? std::optional<std::string>("") : std::nullopt;
    };
    const auto hip = mouse_float("MouseSensitivity");
    const auto hip_value = hip ? parse_number(*hip) : std::nullopt;
    // A saved local profile can omit the roaming ADS and scope defaults. Loose copies may be partial.
    const bool use_mouse_defaults = local_profile && hip_value && *hip_value >= .001 && *hip_value <= 10;
    const auto multiplier = [&](const char* key) -> std::optional<std::string> {
        auto value = mouse_float(key);
        if (value || !use_mouse_defaults) return value;
        return "1";
    };
    number(hip, "Mouse sensitivity", .001, 10, result,
           [](double v) { return std::clamp(v, .001, 10.); },
           [](PlayerSettings& s, double v) { s.sensitivity = v; });
    const auto multiplier_range = [](double v) { return std::clamp(v, .01, 10.); };
    number(multiplier("MouseSensitivityADS"), "ADS sensitivity", .01, 10, result, multiplier_range,
           [](PlayerSettings& s, double v) { s.ads = v; });
    number(multiplier("MouseSensitivityZoomed"), "Scoped sensitivity", .01, 10, result,
           multiplier_range, [](PlayerSettings& s, double v) { s.scope = v; });
    number(ini.setting("OverallVolume"), "Master volume", 0, 1, result, {},
           [](PlayerSettings& s, double v) { s.volume = static_cast<float>(v); });
    boolean(ini.setting("InvertMouse"), "Invert mouse Y", "On", "Off", result,
            [](PlayerSettings& s, bool v) { s.invert_mouse_y = v; });
    boolean(ini.setting("DefaultToWalk"), "Default movement: walk", "On", "Off", result,
            [](PlayerSettings& s, bool v) { s.default_to_walk = v; });
    // VALORANT writes only values that differ from the game default, so a missing minimap key
    // means the default (bDefaultValue and DefaultValue of SDA_Bool_Minimap* and SDA_Float_Minimap*
    // in VALORANT_13.09). Keep the original units through import, editing and storage.
    const auto or_default = [&](const char* key, const char* fallback) {
        auto raw = ini.setting(key);
        return raw ? raw : std::optional<std::string>(fallback);
    };
    // Desktop defaults from SDA_Bool_* in VALORANT_13.09 (console-only overrides ignored).
    boolean(or_default("LeftHanded", "False"), "Viewmodel Position", "Left", "Right", result,
            [](PlayerSettings& s, bool v) { s.left_handed = v; });
    boolean(or_default("HoldInputForADS", "False"), "Aim down sights", "Hold", "Toggle", result,
            [](PlayerSettings& s, bool v) { s.ads_toggle = !v; });
    boolean(or_default("HoldInputForSniperScopes", "False"), "Sniper rifle aim", "Hold", "Toggle",
            result, [](PlayerSettings& s, bool v) { s.sniper_ads_toggle = !v; });
    boolean(or_default("CycleThroughSniperZoomLevels", "True"), "2x zoom (toggle scope)",
            "Second click", "2x key only", result,
            [](PlayerSettings& s, bool v) { s.scope_zoom_key_only = !v; });
    boolean(or_default("AutoEquipPrioritizeStrongest", "False"), "Auto-equip prioritizes",
            "Strongest", "Most recently equipped", result,
            [](PlayerSettings& s, bool v) { s.auto_equip_strongest = v; });
    boolean(or_default("AutoEquipSkipsMelee", "False"), "Don't auto-equip melee", "On", "Off",
            result, [](PlayerSettings& s, bool v) { s.auto_equip_skip_melee = v; });
    boolean(or_default("ShowBlood", "True"), "Damage effect", "Blood", "Sparks", result,
            [](PlayerSettings& s, bool v) {
                s.headshot_effect = v ? HeadshotEffect::blood : HeadshotEffect::sparks;
            });
    // The rest change only when VALORANT saved them.
    const auto shown = [&](const char* key, const char* label,
                           std::function<void(PlayerSettings&, bool)> apply) {
        number(ini.setting(key), label, 0, 3, result, {},
               [apply](PlayerSettings& s, double v) { apply(s, v != 0); });
    };
    shown("PlayerPerfShowFrameRate", "Performance counter",
          [](PlayerSettings& s, bool v) { s.performance_counter = v; });
    shown("PlayerPerfShowNetworkRtt", "Network RTT",
          [](PlayerSettings& s, bool v) { s.show_network_rtt = v; });
    shown("PlayerPerfShowPacketLossPercentage", "Packet loss",
          [](PlayerSettings& s, bool v) { s.show_packet_loss = v; });
    const auto whole = [](double v) { return std::round(v); };
    number(ini.setting("NvidiaReflexLowLatencySetting"), "NVIDIA Reflex", 0, 2, result, whole,
           [](PlayerSettings& s, double v) { s.reflex = static_cast<int>(v); });
    number(ini.setting("AnisotropicFiltering"), "Anisotropic Filtering", 1, 16, result, whole,
           [](PlayerSettings& s, double v) { s.anisotropic_filtering = static_cast<int>(v); });
    boolean(ini.setting("LimitFramerateInBackground"), "Limit FPS in background", "On", "Off",
            result, [](PlayerSettings& s, bool v) { s.limit_fps_background = v; });
    number(ini.setting("MaxFramerateInBackground"), "Max FPS in background", 1, 10000, result,
           whole, [](PlayerSettings& s, double v) { s.max_fps_background = static_cast<int>(v); });
    // MaxFramerateAlways stays saved while its limit is off.
    if (const auto limit = ini.setting("LimitFramerateAlways"); limit && parse_bool(*limit) == true) {
        number(ini.setting("MaxFramerateAlways"), "FPS cap", 1, 10000, result, whole,
               [](PlayerSettings& s, double v) { s.cap = static_cast<int>(v); });
    }
    boolean(or_default("MinimapRotates", "True"), "Minimap rotate", "On", "Off", result,
            [](PlayerSettings& s, bool v) { s.minimap_rotates = v; });
    boolean(or_default("MinimapTranslates", "True"), "Minimap keeps player centered", "On",
            "Off", result, [](PlayerSettings& s, bool v) { s.minimap_centered = v; });
    number(or_default("MinimapSize", "1.1"), "Minimap size", .8, 1.2, result, thousandths,
           [](PlayerSettings& s, double v) { s.minimap_size = static_cast<float>(v); });
    number(or_default("MinimapZoom", "0.9"), "Minimap zoom", .5, 2, result,
           thousandths,
           [](PlayerSettings& s, double v) { s.minimap_zoom = static_cast<float>(v); });
    boolean(or_default("EnableMinimapVisionCones", "True"), "Minimap vision cones", "On",
            "Off", result, [](PlayerSettings& s, bool v) { s.minimap_vision_cones = v; });
    boolean(ini.setting("ShowBulletTracers"), "Bullet tracers", "On", "Off", result,
            [](PlayerSettings& s, bool v) { s.tracers.enabled = v; });
    if (const auto raw = ini.setting("ColorBlindMode")) {
        static constexpr std::array names{"Red", "Purple", "Yellow (deuteranopia)",
                                          "Yellow (protanopia)"};
        const auto value = parse_number(*raw);
        if (value && (*value == 0 || *value == 1 || *value == 2 || *value == 3)) {
            const int mode = static_cast<int>(*value);
            result.changes.push_back({"Enemy highlight color", names[mode],
                                      [mode](PlayerSettings& s) { s.enemy_highlight = mode; }});
        } else {
            result.warnings.push_back("Enemy highlight color: unsupported value; kept yours.");
        }
    }
    if (const auto raw = ini.setting("SavedCrosshairProfileData")) {
        crosshair_profiles(*raw, result);
    }
    result.warnings.push_back(
        "Corpses, voice, chat, skins, anti-aliasing and graphics quality options are not "
        "imported.");
    result.warnings.push_back(
        "Focus mode, spectator-only and resolution scaling crosshair behavior is not "
        "reproduced.");
    result.unhandled += ini.unused();
}

// Port: open-aim app/valorant-import.js:140-152 @e2f5531.
void display_settings(const std::string& text, ValorantImport& result)
{
    Ini ini(text);
    const std::string section = "/Script/ShooterGame.ShooterGameUserSettings:";
    boolean(ini.read(section + "bUseVSync"), "VSync (requires restart)", "On", "Off", result,
            [](PlayerSettings& s, bool v) { s.vsync = v; });
    if (const auto raw = ini.read(section + "bShouldLetterbox")) {
        if (const auto value = parse_bool(*raw)) {
            result.warnings.push_back(std::string("Aspect ratio method (") +
                                      (*value ? "letterbox" : "fill") +
                                      "). Choose AIMVAL's aspect ratio method in Video settings.");
        } else {
            result.warnings.push_back("Aspect ratio method: invalid boolean.");
        }
    }
    const auto x = ini.read(section + "ResolutionSizeX");
    const auto y = ini.read(section + "ResolutionSizeY");
    if (x && y) {
        const auto w = parse_number(*x), h = parse_number(*y);
        if (w && h && *w == std::floor(*w) && *h == std::floor(*h) && *w >= 640 && *w <= 7680 &&
            *h >= 480 && *h <= 4320 && *w / *h >= 1 && *w / *h <= 4) {
            result.warnings.push_back(std::format(
                "Render resolution {}x{}. Choose AIMVAL's resolution in Video settings.", *w, *h));
        } else {
            result.warnings.push_back("Resolution is outside the supported range.");
        }
    }
    result.warnings.push_back(
        "Monitor, window mode, graphics quality and FPS caps stay as configured in AimVal.");
    result.unhandled += ini.unused();
}

// Port: open-aim app/valorant-import.js:62-64 and 92-103 @e2f5531.
// AimVal stores Win32 key codes.
void bindings(const std::string& text, ValorantImport& result)
{
    static const std::map<std::string, std::pair<std::string, std::string>> actions{
        // VALORANT's own action names (ShooterGame/Config/DefaultInput.ini). Its abilities are
        // Grenade (C), Ability1 (Q) and Ability2 (E); AIMVAL numbers the same keys 1 to 3.
        {"Activate_Primary", {"equipPrimary", "primary weapon"}},
        {"Activate_Secondary", {"equipSecondary", "secondary weapon"}},
        {"Activate_Melee", {"equipMelee", "melee"}}, {"Activate_Level", {"equipSpike", "spike"}},
        {"EquipLastUsed", {"equipLast", "last equipped weapon"}},
        {"Activate_GrenadeAbility", {"ability1", "ability 1"}},
        {"Activate_Ability1", {"ability2", "ability 2"}},
        {"Activate_Ability2", {"ability3", "ability 3"}},
        {"Activate_Ultimate", {"ultimate", "ultimate"}}, {"UseObject", {"use", "use"}},
        {"ToggleZoomLevel", {"adsZoom2", "toggle zoom level"}}, {"ToggleMap", {"bigMap", "map"}},
        {"ToggleShop", {"buyMenu", "buy menu"}}, {"AllChat", {"allChat", "global chat"}},
        {"PrimaryTrigger", {"fire", "fire"}}, {"SecondaryTrigger", {"ads", "aim down sights"}},
        {"Forward", {"moveForward", "forward"}}, {"Backward", {"moveBack", "backward"}},
        {"Left", {"moveLeft", "left"}}, {"Right", {"moveRight", "right"}},
        {"Jump", {"jump", "jump"}}, {"Crouch", {"crouch", "crouch"}},
        {"Walk", {"walk", "walk"}}, {"Use", {"use", "use"}}, {"Fire", {"fire", "fire"}},
        {"AltFire", {"ads", "aim down sights"}}, {"Reload", {"reload", "reload"}},
        {"EquipPrimary", {"equipPrimary", "primary weapon"}},
        {"EquipMelee", {"equipMelee", "melee"}}, {"Inspect", {"inspect", "inspect"}},
        {"ShowMap", {"bigMap", "map"}}, {"BuyMenu", {"buyMenu", "buy menu"}},
        {"ShowScoreboard", {"scoreboard", "scoreboard"}},
    };
    static const std::map<std::string, unsigned> keys{
        {"None", 0}, {"LeftMouseButton", VK_LBUTTON}, {"MiddleMouseButton", VK_MBUTTON},
        {"RightMouseButton", VK_RBUTTON}, {"ThumbMouseButton", VK_XBUTTON1},
        {"ThumbMouseButton2", VK_XBUTTON2}, {"MouseScrollUp", 255}, {"MouseScrollDown", 256},
        {"SpaceBar", VK_SPACE}, {"LeftControl", VK_LCONTROL}, {"RightControl", VK_RCONTROL},
        {"LeftShift", VK_LSHIFT}, {"RightShift", VK_RSHIFT}, {"LeftAlt", VK_LMENU},
        {"RightAlt", VK_RMENU}, {"Up", VK_UP}, {"Down", VK_DOWN}, {"Left", VK_LEFT},
        {"Right", VK_RIGHT}, {"Apostrophe", VK_OEM_7}, {"Tilde", VK_OEM_3},
        {"CapsLock", VK_CAPITAL}, {"Enter", VK_RETURN}, {"Tab", VK_TAB}, {"BackSpace", VK_BACK},
        {"Hyphen", VK_OEM_MINUS}, {"Equals", VK_OEM_PLUS}, {"LeftBracket", VK_OEM_4},
        {"RightBracket", VK_OEM_6}, {"Backslash", VK_OEM_5}, {"Semicolon", VK_OEM_1},
        {"Comma", VK_OEM_COMMA}, {"Period", VK_OEM_PERIOD}, {"Slash", VK_OEM_2},
        {"Zero", '0'}, {"One", '1'}, {"Two", '2'}, {"Three", '3'}, {"Four", '4'},
        {"Five", '5'}, {"Six", '6'}, {"Seven", '7'}, {"Eight", '8'}, {"Nine", '9'},
    };
    const auto doc = json::parse(text);
    if (!doc.is_object() || !doc.contains("actionMappings") || !doc["actionMappings"].is_array()) {
        throw std::runtime_error("Invalid key bindings file.");
    }
    auto entries = doc["actionMappings"];
    // Movement is saved as axes: MoveForward and MoveRight, one key per direction.
    if (const auto axes = doc.find("axisMappings"); axes != doc.end() && axes->is_array()) {
        for (auto entry : *axes) {
            const auto name = entry.is_object() ? entry.value("name", json("")) : json("");
            const auto scale = entry.is_object() ? entry.value("scale", json(0)) : json(0);
            const bool forward = name == "MoveForward";
            if ((!forward && name != "MoveRight") || !scale.is_number() || scale == 0) {
                ++result.unhandled;
                continue;
            }
            const bool positive = scale.get<double>() > 0;
            entry["name"] = forward ? (positive ? "Forward" : "Backward")
                                    : (positive ? "Right" : "Left");
            entries.push_back(std::move(entry));
        }
    }
    std::optional<bool> wheel_cycle;
    for (const auto& entry : entries) {
        try {
            if (const auto name = entry.value("name", "");
                name == "NextWeapon" || name == "PrevWeapon") {
                wheel_cycle = wheel_cycle.value_or(false) ||
                    entry.value("key", "").starts_with("MouseScroll");
                continue;
            }
            const auto action = actions.find(entry.value("name", ""));
            const auto name = entry.value("key", "");
            const auto key = keys.find(name);
            const bool letter = name.size() == 1 && name[0] >= 'A' && name[0] <= 'Z';
            const auto slot = entry.value("bindIndex", json(-1));
            if (action == actions.end() || (!letter && key == keys.end()) ||
                !slot.is_number_integer() || (slot != 0 && slot != 1) ||
                entry.value("characterName", "None") != "None" ||
                entry.value("tapHoldType", "None") != "None" || entry.value("shift", false) ||
                entry.value("ctrl", false) || entry.value("alt", false) ||
                entry.value("cmd", false)) {
                ++result.unhandled;
                continue;
            }
            const auto index = slot.get<unsigned>();
            const unsigned layout_code = letter ? static_cast<unsigned>(name[0]) : key->second;
            const unsigned code = (layout_code >= '0' && layout_code <= '9')
                ? layout_code : av::physical_key_from_layout(layout_code);
            const auto id = action->second.first;
            result.changes.push_back({
                std::format("Key: {} ({})", action->second.second, index + 1),
                format_keybind_code(code),
                [id, index, code](PlayerSettings& s) { bind_key(s, id, index, code); }});
        } catch (const json::exception&) {
            // Unsupported overrides leave the current binding intact.
            ++result.unhandled;
        }
    }
    if (wheel_cycle) {
        result.changes.push_back({"Scroll weapon cycle", *wheel_cycle ? "On" : "Off",
                                  [on = *wheel_cycle](PlayerSettings& s) { s.scroll_cycle = on; }});
    }
    result.warnings.push_back(
        "Bindings files may hold only overrides. Agent bindings, modifier combinations and "
        "unsupported actions are skipped.");
}

}

std::string keybind_character(unsigned key)
{
    if (key >= '0' && key <= '9') return std::string(1, static_cast<char>(key));
    const auto scan = av::physical_key_scan(key);
    if (!scan) return {};
#ifdef _WIN32
    const auto layout_key = MapVirtualKeyW(scan, MAPVK_VSC_TO_VK);
    const auto character = static_cast<wchar_t>(MapVirtualKeyW(layout_key, MAPVK_VK_TO_CHAR) & 0xffff);
#else
    const auto* position = av::key_position_from_scan(scan & 0xff, (scan & 0xff00) != 0);
    const auto symbol = position ? SDL_GetKeyFromScancode(position->scancode, SDL_KMOD_NONE, false) : SDLK_UNKNOWN;
    const auto character = symbol & (SDLK_SCANCODE_MASK | SDLK_EXTENDED_MASK)
        ? L'\0' : static_cast<wchar_t>(std::towupper(static_cast<wint_t>(symbol)));
#endif
    char utf8[4]{};
    const auto count = character > L' '
        ? WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, &character, 1, utf8, sizeof(utf8), nullptr, nullptr)
        : 0;
    return std::string(utf8, count);
}

std::string format_keybind_code(unsigned vk)
{
    switch (vk) {
    case 0: return "Unbound";
    case VK_LBUTTON: return "Mouse 1";
    case VK_RBUTTON: return "Mouse 2";
    case VK_MBUTTON: return "Mouse 3";
    case VK_XBUTTON1: return "Mouse 4";
    case VK_XBUTTON2: return "Mouse 5";
    case 255: return "Wheel up";
    case 256: return "Wheel down";
    case 257: return "Wheel left";
    case 258: return "Wheel right";
    default: break;
    }
    if (auto character = keybind_character(vk); !character.empty()) return character;
    auto scan = av::physical_key_scan(vk);
#ifdef _WIN32
    if (!scan) scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
    char name[32]{};
    const auto code = ((scan & 0xff) << 16) | ((scan & 0xff00) ? (1 << 24) : 0);
    return GetKeyNameTextA(code, name, sizeof(name)) ? std::string(name) : std::to_string(vk);
#else
    const auto* position = scan ? av::key_position_from_scan(scan & 0xff, (scan & 0xff00) != 0) : av::key_position(vk);
    const std::string name = position ? SDL_GetScancodeName(position->scancode) : "";
    return name.empty() ? std::to_string(vk) : name;
#endif
}

std::size_t ValorantImport::active_profile() const
{
    const auto it = std::ranges::find_if(profiles, [](const auto& p) { return p.active; });
    return it == profiles.end() ? 0 : static_cast<std::size_t>(it - profiles.begin());
}

PlayerSettings ValorantImport::apply(PlayerSettings settings, std::size_t profile) const
{
    for (const auto& change : changes) {
        change.apply(settings);
    }
    if (profile < profiles.size()) {
        settings.crosshair = profiles[profile].crosshair;
    }
    return settings;
}

// Port: open-aim app/valorant-import-ipc.js:13-30 @e2f5531.
fs::path valorant_config_root()
{
    const auto local = _wgetenv(L"LOCALAPPDATA");
    const auto home = _wgetenv(L"USERPROFILE");
    return (local && *local ? fs::path(local) : fs::path(home ? home : L"") / "AppData/Local") /
        "VALORANT/Saved/Config";
}

bool valorant_running()
{
    return av::running_executable(L"VALORANT-Win64-Shipping.exe", L"VALORANT.exe");
}

// The test holds this same read handle while a second process renames and deletes the file.
HANDLE open_valorant_settings(const fs::path& file)
{
    const auto handle = CreateFileW(file.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_SHARING_VIOLATION) {
            throw std::runtime_error("The settings file is locked by another application. Close it and retry.");
        }
        throw std::runtime_error("Could not open the settings file.");
    }
    return handle;
}

ValorantImport read_valorant(const std::vector<fs::path>& files, const fs::path& config_root)
{
    constexpr auto max_size = 2 * 1024 * 1024;
    if (files.size() > 3) {
        throw std::runtime_error("Select up to three settings files from one account.");
    }
    ValorantImport result;
    std::set<std::wstring> names;
    fs::path account;
    for (const auto& file : files) {
        if (valorant_running()) throw std::runtime_error("Close VALORANT to import settings.");
        auto name = file.filename().wstring();
        std::ranges::transform(name, name.begin(), [](wchar_t c) { return std::towlower(c); });
        if (name != L"riotusersettings.ini" && name != L"gameusersettings.ini" &&
            name != L"backupkeybinds.json") {
            throw std::runtime_error(
                "Select RiotUserSettings.ini, GameUserSettings.ini or BackupKeybinds.json.");
        }
        if (!names.insert(name).second) {
            throw std::runtime_error("Choose only one copy of each file, from the same account.");
        }
        auto folder = fs::weakly_canonical(file.parent_path());
        if (_wcsicmp(folder.filename().c_str(), L"Windows") == 0 ||
            _wcsicmp(folder.filename().c_str(), L"WindowsClient") == 0) {
            folder = folder.parent_path();
        }
        if (!account.empty() && _wcsicmp(folder.c_str(), account.c_str()) != 0) {
            throw std::runtime_error("Choose files from one account.");
        }
        account = folder;
        std::string text(max_size + 1, '\0');
        DWORD count{};
        {
            const std::unique_ptr<void, decltype(&CloseHandle)> handle(
                open_valorant_settings(file), CloseHandle);
            if (GetFileType(handle.get()) != FILE_TYPE_DISK ||
                !ReadFile(handle.get(), text.data(), static_cast<DWORD>(text.size()), &count, nullptr)) {
                throw std::runtime_error("Could not read the settings file.");
            }
        }
        if (count > max_size) throw std::runtime_error("Choose settings files under 2 MB.");
        text.resize(count);
        if (text.starts_with("\xef\xbb\xbf")) {
            text.erase(0, 3);
        }
        if (name == L"riotusersettings.ini") {
            std::error_code ec;
            const auto source_dir = fs::weakly_canonical(file, ec).parent_path();
            const bool account_folder = !ec &&
                _wcsicmp(source_dir.filename().c_str(), L"Windows") == 0 &&
                source_dir.parent_path() != source_dir.parent_path().parent_path();
            const auto local_root = fs::weakly_canonical(config_root, ec);
            const bool local_profile = !config_root.empty() && account_folder && !ec &&
                _wcsicmp(source_dir.parent_path().parent_path().c_str(), local_root.c_str()) == 0;
            riot_settings(text, local_profile, result);
        } else if (name == L"gameusersettings.ini") {
            display_settings(text, result);
        } else {
            bindings(text, result);
        }
    }
    if (valorant_running()) throw std::runtime_error("Close VALORANT to import settings.");
    return result;
}

bool import_valorant(const std::vector<fs::path>& files, PlayerSettings& settings)
{
    const auto result = read_valorant(files);
    settings = result.apply(settings, result.active_profile());
    return !result.changes.empty() || !result.profiles.empty();
}

LocalCrosshairProfiles read_local_crosshair_profiles(const fs::path& config_root)
{
    using Status = LocalCrosshairStatus;
    try {
        std::error_code ec;
        if (config_root.empty() || (!fs::exists(config_root, ec) && !ec)) {
            return {Status::missing_config, {}};
        }
        const auto read = [](const fs::path& path) {
            constexpr unsigned limit = 2 * 1024 * 1024;
            const std::unique_ptr<void, decltype(&CloseHandle)> handle(
                open_valorant_settings(path), CloseHandle);
            std::string text(limit + 1, '\0');
            DWORD count{};
            if (GetFileType(handle.get()) != FILE_TYPE_DISK ||
                !ReadFile(handle.get(), text.data(), static_cast<DWORD>(text.size()), &count, nullptr) ||
                count > limit) {
                throw std::runtime_error("Could not read settings.");
            }
            text.resize(count);
            if (text.starts_with("\xef\xbb\xbf")) text.erase(0, 3);
            return text;
        };
        Ini machine(read(config_root / "WindowsClient" / "RiotLocalMachine.ini"));
        const auto user = machine.read("UserInfo:LastKnownUser");
        if (!user || user->empty()) return {};

        fs::path newest;
        fs::file_time_type newest_time{};
        const auto id = fs::u8path(*user).wstring();
        for (const auto& entry : fs::directory_iterator(config_root)) {
            const auto name = entry.path().filename().wstring();
            if (name.size() < id.size() || _wcsnicmp(name.c_str(), id.c_str(), id.size()) != 0 ||
                (name.size() > id.size() && name[id.size()] != L'-') || !entry.is_directory()) {
                continue;
            }
            const auto file = entry.path() / "Windows" / "RiotUserSettings.ini";
            if (!fs::exists(file)) continue;
            const auto modified = fs::last_write_time(file);
            if (newest.empty() || modified > newest_time ||
                (modified == newest_time && file < newest)) {
                newest = file;
                newest_time = modified;
            }
        }
        if (newest.empty()) return {};
        const auto text = read(newest);
        if (text.find("[Settings]") == std::string::npos) return {};
        Ini ini(text);
        const auto raw = ini.setting("SavedCrosshairProfileData");
        if (!raw) return {Status::no_profiles, {}};
        ValorantImport parsed;
        if (!crosshair_profiles(*raw, parsed)) return {};
        return {parsed.profiles.empty() ? Status::no_profiles : Status::ready,
                std::move(parsed.profiles)};
    } catch (const std::exception&) {
        return {};
    }
}

}
