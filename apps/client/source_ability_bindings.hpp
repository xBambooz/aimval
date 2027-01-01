#pragma once

#include "source_ability_cues.hpp"

#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace aimval {

inline constexpr std::string_view source_hush_concuss_receipt =
    "7d75176960b62d6c303740c915509fb28e527286939f0e69af5cb3bd833078e7";
inline constexpr std::string_view source_hush_equip_receipt =
    "e9b04d8d059d5be3c04f6f26788e7b25680c720059278adb5513750fa2009609";
inline constexpr std::string_view source_jett_receipt =
    "e31b4185bd2a40d790b86799b2b1709b58b816c6158df8145efc164c8b908a6e";

inline constexpr std::array source_camera_receipts{
    source_hush_concuss_receipt, source_hush_equip_receipt, source_hush_equip_receipt,
    source_jett_receipt
};

struct SourceNotifyBinding {
    std::string montage, asset, cue;
    float max_seconds{};
    bool follow{};
};

struct SourceAbilityBindings {
    std::array<bool, source_camera_cues.size()> camera{};
    std::vector<SourceNotifyBinding> notifies;
    [[nodiscard]] bool any() const
    {
        return std::ranges::any_of(camera, [](bool v) { return v; }) || !notifies.empty();
    }
};

// A local source bake supplies only its real descriptor cue names, exact receipt
// hashes and actual montage notify asset paths. Missing/unknown entries remain disabled.
inline SourceAbilityBindings source_ability_bindings(const nlohmann::json& manifest,
                                                      std::span<const std::string> descriptor_cues)
{
    SourceAbilityBindings out;
    if (!manifest.is_object() || !manifest.contains("schema") ||
        !manifest["schema"].is_number_integer() || manifest["schema"] != 1) return out;
    const auto declared = [&](std::string_view cue) {
        return std::ranges::find(descriptor_cues, cue) != descriptor_cues.end();
    };
    if (const auto it = manifest.find("cameraCues"); it != manifest.end() && it->is_object())
        for (std::size_t i = 0; i < source_camera_cues.size(); ++i) {
            const auto key = std::string(source_camera_cues[i].name);
            const auto found = it->find(key);
            out.camera[i] = found != it->end() && found->is_string() &&
                found->get_ref<const std::string&>() == source_camera_receipts[i] && declared(key);
        }
    if (const auto it = manifest.find("notifyCues"); it != manifest.end() && it->is_array()) {
        for (const auto& row : *it) {
            if (out.notifies.size() >= 32 || !row.is_object()) break;
            const auto str = [&](const char* key) -> std::string {
                const auto v = row.find(key);
                return v != row.end() && v->is_string() ? v->get<std::string>() : std::string{};
            };
            auto montage = str("montage"), asset = str("asset"), cue = str("cue");
            if (!montage.starts_with("hush.Q.") || asset.empty() || asset.size() > 512 ||
                !cue.starts_with("source-ability_hush_q_") || str("receipt") != source_hush_equip_receipt ||
                !declared(cue) || !row.contains("maxSeconds") || !row["maxSeconds"].is_number() ||
                !row.contains("follow") || !row["follow"].is_boolean()) continue;
            const float max_seconds = row["maxSeconds"].get<float>();
            if (!std::isfinite(max_seconds) || max_seconds <= 0.f || max_seconds > 10.f) continue;
            if (std::ranges::any_of(out.notifies, [&](const auto& saved) {
                    return saved.montage == montage && saved.asset == asset;
                })) continue;
            out.notifies.push_back({std::move(montage), std::move(asset), std::move(cue),
                                    max_seconds, row["follow"].get<bool>()});
        }
    }
    return out;
}

} // namespace aimval
