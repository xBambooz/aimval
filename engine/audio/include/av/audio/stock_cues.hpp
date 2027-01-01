#pragma once

// Runtime reader for the MIT open-aim stock-s0 cooker manifest (PR #94).
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace av::audio {

struct StockActionContext {
    bool equip_initial = false;
    bool last_shot = false;
};

struct StockClip {
    std::string path;
    float gain;
    unsigned delay_ms;
};

using StockTimeline = std::vector<std::vector<StockClip>>;
using StockCues = std::map<std::string, StockTimeline, std::less<>>;
using StockAudio = std::map<std::string, StockCues, std::less<>>;

inline constexpr std::string_view stock_audio_manifest = "stock-s0/manifest.json";
inline constexpr std::array stock_weapon_ids{"ares", "bucky", "bulldog", "guardian", "classic", "frenzy",
    "ghost", "judge", "marshal", "odin", "operator", "outlaw", "phantom", "sheriff",
    "shorty", "spectre", "stinger", "vandal", "bandit", "warden", "headhunter", "tourdeforce"};

inline constexpr bool valid_stock_clip(std::string_view path)
{
    constexpr std::string_view prefix = "stock-s0/clips/";
    if (!path.starts_with(prefix) || !path.ends_with(".wav")) return false;
    const auto name = path.substr(prefix.size(), path.size() - prefix.size() - 4);
    return name.size() == 64 && name.find_first_not_of("0123456789abcdef") == name.npos;
}

inline bool stock_default_skin(std::string_view weapon, std::string_view skin)
{
    return weapon == "headhunter" || weapon == "tourdeforce" || skin.empty() ||
        skin == "default" || skin == weapon || skin == "default-" + std::string(weapon);
}

template<class Available>
StockAudio read_stock_audio(const nlohmann::json& source, Available&& available)
{
    StockAudio result;
    if (!source.is_object() || !source.contains("version") || source["version"] != 1 ||
        !source.contains("weapons") || !source["weapons"].is_object()) return result;
    constexpr std::array cues{"fire", "alternate", "fire_last", "equip", "equip_initial",
        "inspect", "reload", "enemy_equip", "enemy_reload", "enemy_inspect"};
    const auto parse = [&](const nlohmann::json& value) -> std::optional<StockTimeline> {
        if (!value.is_array() || value.empty() || value.size() > 32) return {};
        StockTimeline timeline;
        for (const auto& source_row : value) {
            if (!source_row.is_array() || source_row.empty() || source_row.size() > 32) return {};
            std::vector<StockClip> row;
            for (const auto& raw : source_row) {
                if (!raw.is_object() || !raw.contains("path") || !raw["path"].is_string() ||
                    !raw.contains("gain") || !raw["gain"].is_number() ||
                    !raw.contains("delay_ms") || !raw["delay_ms"].is_number_integer()) return {};
                const auto path = raw["path"].get<std::string>();
                const auto gain = raw["gain"].get<double>();
                const auto delay = raw["delay_ms"].get<double>();
                if (!valid_stock_clip(path) || !std::isfinite(gain) || gain <= 0 || gain > 2 ||
                    delay < 0 || delay > 120000 || (!row.empty() && delay != row.front().delay_ms) ||
                    !available(path)) return {};
                row.push_back({path, static_cast<float>(gain), static_cast<unsigned>(delay)});
            }
            timeline.push_back(std::move(row));
        }
        return timeline;
    };
    for (const auto& [weapon, entry] : source["weapons"].items()) {
        if (std::ranges::find(stock_weapon_ids, weapon) == stock_weapon_ids.end() || !entry.is_object()) continue;
        StockCues parsed;
        for (const auto name : cues) {
            const auto item = entry.find(name);
            if (item == entry.end()) continue;
            if (auto timeline = parse(*item)) parsed.emplace(name, std::move(*timeline));
        }
        if (const auto enemy = entry.find("enemy"); enemy != entry.end() && enemy->is_object()) {
            for (const auto aspect : {"toward", "beside", "away"}) {
                if (const auto item = enemy->find(aspect); item != enemy->end())
                    if (auto timeline = parse(*item)) parsed.emplace("enemy_" + std::string(aspect), std::move(*timeline));
            }
        }
        if (!parsed.empty()) result.emplace(weapon, std::move(parsed));
    }
    return result;
}

inline const StockTimeline* choose_stock_timeline(const StockCues& profile,
    std::string_view weapon, std::string_view skin, std::string_view cue,
    bool remote, StockActionContext action = {})
{
    const auto lookup = [&](std::string_view key) -> const StockTimeline* {
        const auto found = profile.find(key);
        return found == profile.end() ? nullptr : &found->second;
    };
    // Champions 2021 shares the S0 AK47 fire/equip events (source Wwise EventId
    // 2112833783). Keep its distinct inspect and kill presentation owned by the skin bank.
    const bool champs_stock = weapon == "vandal" &&
        (skin == "champions-vandal" || skin == "champions-vandal-mvp" ||
         skin == "champions-vandal-standard") &&
        (cue == "fire" || cue == "alternate" || cue == "equip");
    if (!stock_default_skin(weapon, skin) && !champs_stock) return nullptr;
    if (remote && cue == "enemy") return lookup("enemy_beside");
    if (remote) {
        if (cue == "equip" || cue == "inspect")
            return lookup("enemy_" + std::string(cue));
        return nullptr;
    }
    if (cue == "equip" && action.equip_initial) {
        if (const auto* result = lookup("equip_initial")) return result;
    }
    if (cue == "fire" && action.last_shot) {
        if (const auto* result = lookup("fire_last")) return result;
    }
    if (cue == "alternate" && weapon != "bucky") {
        if (const auto* result = lookup("alternate")) return result;
        return lookup("fire");
    }
    // Reload timings vary by weapon and need dedicated shell/empty action state; the existing
    // runtime owns their authoritative clock. Do not replace it with a raw source timeline here.
    if (cue == "fire" || cue == "alternate" || cue == "equip" || cue == "inspect") return lookup(cue);
    return nullptr;
}

} // namespace av::audio
