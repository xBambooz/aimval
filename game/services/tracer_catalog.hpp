#pragma once

// Default (non-custom) tracer data, hand-written from the Valorant 13.09 game data
// (docs/TRACERS_SPEC.md, Resolved values). One entry per tracer class or skin variant;
// the weapon map and the skin variant map sit next to it. The custom tracer mode does
// not use any of this.

#include "av/core/json.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace aimval {

struct TracerGradient {
    std::array<float, 3> from{1, 1, 1}, to{1, 1, 1};
};

struct TracerMi {
    std::string name;
    float exp{1}, mult{1}, power{1};
    std::array<float, 3> param{};
};

struct TracerEntry {
    std::string id;
    // "1p" or "3p"; 3P is the enemy look.
    std::string view{"1p"};
    double lifetime{.6};
    double width_m{.02};
    std::array<float, 3> start_color{1, 1, 1};
    float start_alpha_min{.8f}, start_alpha_max{1.f};
    // "cycle": alpha = start alpha * intensity. "linear_to_zero": alpha fades from the
    // start alpha to zero over the lifetime, then multiplied by the cycle value.
    std::string alpha_over_life{"cycle"};
    // Two or more modules multiply, e.g. Prelude to Chaos.
    std::vector<TracerGradient> color_scale_over_life;
    // Empty means the weapon's cycle (the enemy 3P tracer).
    std::vector<float> intensity_cycle;
    bool depth_test{false};
    std::string system, material;
    std::string profile_texture, gradient_texture, lut_texture;
    std::optional<TracerMi> mi;
};

// One resolved tracer for a shot: the entry to draw plus the cycle to read.
struct TracerResolved {
    const TracerEntry* entry{};
    const std::vector<float>* cycle{};

    [[nodiscard]] float intensity(std::uint32_t shot) const
    {
        if (!cycle || cycle->empty()) return 1.f;
        return (*cycle)[shot % cycle->size()];
    }
};

class TracerCatalog {
public:
    // Loads data/tracers/tracers.json under root. A missing or invalid file keeps the
    // built-in defaults so the game still draws a sane tracer.
    static TracerCatalog load(const std::filesystem::path& root);

    [[nodiscard]] const TracerEntry* find(std::string_view id) const
    {
        const auto it = by_id_.find(lower(id));
        return it == by_id_.end() ? nullptr : &entries_[it->second];
    }

    // Weapon default tracer. Unknown weapons fall back to Tracer_1P.
    [[nodiscard]] const TracerEntry* for_weapon(std::string_view weapon) const
    {
        const auto it = weapons_.find(lower(weapon));
        if (it != weapons_.end()) {
            if (it->second == skipped_) return nullptr;
            return &entries_[it->second];
        }
        return find("tracer_1p");
    }

    // (weapon, skin, level, chroma, enemy) -> tracer. Enemies always get the 3P tracer
    // with the weapon's cycle, whatever skin the shooter has. Unknown skins use the
    // weapon default. Level is reserved: the registry variants already encode the level
    // a skin tracer appears at (the Kuronami standard variant is Lv2 and up).
    [[nodiscard]] TracerResolved resolve(std::string_view weapon, std::string_view skin,
                                         int level, std::string_view chroma,
                                         bool enemy) const
    {
        (void)level;
        const auto* base = for_weapon(weapon);
        if (enemy) {
            const auto* three = find(enemy_id_);
            if (!three) three = find("tracer_3p");
            if (!three) return {base, base ? &base->intensity_cycle : nullptr};
            return {three, base ? &base->intensity_cycle : &three->intensity_cycle};
        }
        const auto* entry = resolve_skin(skin, chroma);
        if (!entry) entry = base;
        return {entry, entry ? &entry->intensity_cycle : nullptr};
    }

    [[nodiscard]] const TracerEntry* resolve_skin(std::string_view skin,
                                                  std::string_view chroma) const
    {
        if (skin.empty()) return nullptr;
        const auto key = lower(skin);
        if (const auto it = skins_.find(key); it != skins_.end()) return &entries_[it->second];
        const auto family = skin_family(key);
        if (!family.empty()) {
            if (!chroma.empty()) {
                const auto variant = family + "-" + lower(chroma);
                if (const auto it = skins_.find(variant); it != skins_.end())
                    return &entries_[it->second];
            }
            if (const auto it = skin_defaults_.find(family); it != skin_defaults_.end())
                return &entries_[it->second];
        }
        return nullptr;
    }

    [[nodiscard]] const std::vector<TracerEntry>& entries() const { return entries_; }

private:
    static std::string lower(std::string_view text)
    {
        std::string out(text);
        std::ranges::transform(out, out.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return out;
    }

    [[nodiscard]] std::string skin_family(const std::string& key) const
    {
        for (const auto& [family, entry] : skin_defaults_) {
            if (key == family || (key.size() > family.size() &&
                key.compare(0, family.size(), family) == 0 && key[family.size()] == '-')) {
                return family;
            }
        }
        return {};
    }

    void add(TracerEntry entry)
    {
        const auto id = lower(entry.id);
        by_id_[id] = entries_.size();
        entries_.push_back(std::move(entry));
    }

    static TracerGradient gradient(const nlohmann::json& value)
    {
        TracerGradient out{};
        if (value.is_array() && value.size() == 2) {
            read_color(value[0], out.from);
            read_color(value[1], out.to);
        }
        return out;
    }

    static void read_color(const nlohmann::json& value, std::array<float, 3>& color)
    {
        if (!value.is_array() || value.size() != 3) return;
        for (std::size_t i = 0; i < 3; ++i) {
            if (value[i].is_number()) color[i] = value[i].get<float>();
        }
    }

    static void read_textures(const nlohmann::json& value, TracerEntry& entry)
    {
        if (!value.is_object()) return;
        entry.profile_texture = value.value("profile", std::string{});
        entry.gradient_texture = value.value("gradient", std::string{});
        entry.lut_texture = value.value("lut", std::string{});
    }

    static void read_mi(const nlohmann::json& value, TracerEntry& entry)
    {
        if (!value.is_object()) return;
        TracerMi mi;
        mi.name = value.value("name", std::string{});
        mi.exp = value.value("exp", 1.f);
        mi.mult = value.value("mult", 1.f);
        mi.power = value.value("power", 1.f);
        read_color(value.value("param", nlohmann::json::array()), mi.param);
        entry.mi = std::move(mi);
    }

    static TracerEntry defaults_1p(std::string id)
    {
        TracerEntry entry;
        entry.id = std::move(id);
        entry.color_scale_over_life.push_back({{15.f, 3.f, .3f}, {1, 1, 1}});
        entry.intensity_cycle = {1, .1f, .02f, .02f};
        entry.system = "VFX/1PSmokes_Tracers/Tracer_1P_VFX";
        entry.profile_texture = "GradientDouble_TEX";
        entry.gradient_texture = "Gradient4px_Grayscale";
        entry.lut_texture = "0_LUT_Variant_TEMPLATE_TEX";
        return entry;
    }

    void load_defaults()
    {
        add(defaults_1p("tracer_1p"));
        auto semi = defaults_1p("tracer_semi_1p");
        semi.intensity_cycle = {1};
        add(std::move(semi));
        auto silent = defaults_1p("tracer_silent_1p");
        silent.lifetime = .06;
        silent.start_alpha_min = .4f;
        silent.start_alpha_max = .6f;
        silent.color_scale_over_life.clear();
        silent.intensity_cycle = {1, .35f, .15f, .1f};
        silent.system = "VFX/1PSmokes_Tracers/Tracer_Silencer_1P_VFX";
        silent.mi = TracerMi{"Tracer_Sov_1P_MI"};
        add(std::move(silent));
        TracerEntry three;
        three.id = "tracer_3p";
        three.view = "3p";
        three.lifetime = .05;
        three.width_m = .08;
        three.start_alpha_min = .5f;
        three.start_alpha_max = .8f;
        three.alpha_over_life = "linear_to_zero";
        three.material = "VFX/Materials/Tracer3P_MI";
        add(std::move(three));
    }

    static TracerCatalog parse(const nlohmann::json& doc);

    std::vector<TracerEntry> entries_;
    std::unordered_map<std::string, std::size_t> by_id_;
    std::unordered_map<std::string, std::size_t> weapons_; // weapon -> entry, skipped_ for none
    std::unordered_map<std::string, std::size_t> skins_;   // variant id -> entry
    std::unordered_map<std::string, std::size_t> skin_defaults_; // family -> entry
    std::string enemy_id_{"tracer_3p"};
    std::size_t skipped_{0};
};

inline TracerCatalog TracerCatalog::parse(const nlohmann::json& doc)
{
    TracerCatalog catalog;
    catalog.enemy_id_ = lower(doc.value("enemy", std::string{"tracer_3p"}));
    // None is a sentinel: the map names it but no entry exists.
    catalog.skipped_ = catalog.entries_.size();
    if (const auto tracers = doc.find("tracers"); tracers != doc.end() && tracers->is_object()) {
        for (const auto& [id, value] : tracers->items()) {
            if (!value.is_object()) continue;
            TracerEntry entry;
            entry.id = id;
            entry.view = value.value("view", std::string{"1p"});
            entry.lifetime = value.value("lifetime", entry.lifetime);
            entry.width_m = value.value("width_m", entry.width_m);
            read_color(value.value("start_color", nlohmann::json::array()), entry.start_color);
            if (const auto alpha = value.find("start_alpha");
                alpha != value.end() && alpha->is_array() && alpha->size() == 2) {
                entry.start_alpha_min = alpha->at(0).get<float>();
                entry.start_alpha_max = alpha->at(1).get<float>();
            }
            entry.alpha_over_life = value.value("alpha_over_life", entry.alpha_over_life);
            if (const auto list = value.find("color_scale_over_life");
                list != value.end() && list->is_array()) {
                for (const auto& module : *list) entry.color_scale_over_life.push_back(gradient(module));
            }
            if (const auto cycle = value.find("intensity_cycle");
                cycle != value.end() && cycle->is_array()) {
                for (const auto& step : *cycle) {
                    if (step.is_number()) entry.intensity_cycle.push_back(step.get<float>());
                }
            }
            entry.depth_test = value.value("depth_test", entry.depth_test);
            entry.system = value.value("system", std::string{});
            if (const auto material = value.find("material");
                material != value.end() && material->is_string()) {
                entry.material = material->get<std::string>();
            }
            read_textures(value.value("textures", nlohmann::json::object()), entry);
            read_mi(value.value("mi", nlohmann::json{}), entry);
            catalog.add(std::move(entry));
        }
    }
    if (const auto weapons = doc.find("weapons"); weapons != doc.end() && weapons->is_object()) {
        for (const auto& [weapon, target] : weapons->items()) {
            if (!target.is_string()) continue;
            const auto id = lower(target.get<std::string>());
            if (id == "none") {
                catalog.weapons_[lower(weapon)] = catalog.skipped_;
                continue;
            }
            if (const auto* entry = catalog.find(id)) {
                catalog.weapons_[lower(weapon)] = catalog.by_id_.at(lower(entry->id));
            }
        }
    }
    if (const auto skins = doc.find("skins"); skins != doc.end() && skins->is_object()) {
        for (const auto& [family, value] : skins->items()) {
            if (!value.is_object()) continue;
            const auto key = lower(family);
            if (const auto def = value.find("default");
                def != value.end() && def->is_string()) {
                if (const auto* entry = catalog.find(def->get<std::string>()))
                    catalog.skin_defaults_[key] = catalog.by_id_.at(lower(entry->id));
            }
            if (const auto variants = value.find("variants");
                variants != value.end() && variants->is_object()) {
                for (const auto& [variant, target] : variants->items()) {
                    if (!target.is_string()) continue;
                    if (const auto* entry = catalog.find(target.get<std::string>()))
                        catalog.skins_[lower(variant)] = catalog.by_id_.at(lower(entry->id));
                }
            }
        }
    }
    return catalog;
}

inline TracerCatalog TracerCatalog::load(const std::filesystem::path& root)
{
    TracerCatalog catalog;
    catalog.load_defaults();
    const auto path = root / "data/tracers/tracers.json";
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return catalog;
    // A malformed file keeps the built-in defaults so the game still draws a tracer.
    try {
        return parse(av::read_json(path));
    } catch (...) {
        return catalog;
    }
}

} // namespace aimval
