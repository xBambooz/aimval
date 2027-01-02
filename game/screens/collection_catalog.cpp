#include "collection_catalog.hpp"

#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/skin_family.hpp"
#include "av/sim/buy_menu.hpp"

#include <algorithm>
#include <format>
#include <string>

namespace aimval {
namespace fs = std::filesystem;

fs::path collection_model_pack(const fs::path& data_root, std::string_view weapon, std::string_view skin_id)
{
    if (skin_id == "default") skin_id = weapon == "melee" ? "knife" : weapon;
    if (skin_id.empty() || skin_id.size() > 64 ||
        skin_id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != skin_id.npos) return {};
    const auto find_pack = [&](const std::string& stem) -> fs::path {
        const auto file = fs::path("viewmodels") / (stem + ".pack");
        for (auto dir = data_root; !dir.empty(); dir = dir.parent_path()) {
            std::error_code ec;
            const auto pack = av::pack_root(dir) / file;
            if (fs::is_regular_file(pack, ec)) return pack;
            if (const auto local = av::FileLayers::from_content(dir).resolve(fs::path("content") / file))
                return *local;
            if (dir == dir.root_path()) break;
        }
        return {};
    };
    const auto stem = std::string(av::skin::pack_alias(skin_id));
    if (av::skin::has_full_standard_pack(stem)) {
        auto full = find_pack(stem + std::string(av::skin::standard_suffix));
        if (!full.empty()) return full;
    }
    return find_pack(stem);
}

// Port: open-aim app/collection.js:12-77 and app/agent-picker.js:10-18 @f74986c.
CollectionCatalog CollectionCatalog::load(const fs::path& data_root)
{
    CollectionCatalog catalog;
    const auto add_skin = [&](WeaponCollection& weapon, SkinItem item) {
        const auto key = weapon.id + "--" + item.id;
        const auto asset = "aim-ui/collection/" + key;
        const auto lab = "ui/menu/collection/" + key + ".webp";
        for (auto dir = data_root; !dir.empty(); dir = dir.parent_path()) {
            const auto layers = av::FileLayers::from_content(dir);
            if (layers.resolve(lab)) {
                item.image_asset = "/" + lab;
                break;
            }
            if (layers.resolve(asset + ".webp")) {
                item.image_asset = "/" + asset + ".webp";
                break;
            }
            if (layers.resolve(asset + ".png")) {
                item.image_asset = "/" + asset + ".png";
                break;
            }
            if (dir == dir.root_path()) {
                break;
            }
        }
        item.preview_pack = collection_model_pack(data_root, weapon.id, item.id);
        item.has_pack = !item.preview_pack.empty();
        weapon.skins.push_back(std::move(item));
    };

    const auto make_weapon = [&](std::string id, std::string label, std::string fallback,
                                 std::initializer_list<SkinItem> items) {
        WeaponCollection wc{std::move(id), std::move(label), std::move(fallback), {}};
        for (const auto& item : items) {
            add_skin(wc, item);
        }
        catalog.weapons.push_back(std::move(wc));
    };

    // port: open-aim app/collection.js WEAPONS @e2f5531, in upstream order.
    make_weapon("vandal", "Vandal", "default-vandal", {
        {"default-vandal", "Vandal", "", "", ""},
        {"champions-vandal", "Champions 2021 Vandal", "champions-vandal", "Normal", ""},
        {"champions-vandal-mvp", "Champions 2021 Vandal", "champions-vandal", "MVP", ""},
        {"vct-2025-vandal", "VCT 2025 Vandal", "", "", ""},
        {"rgx-vandal-yellow", "RGX 11z Pro Vandal", "rgx", "Yellow", "#f2c200"},
        {"rgx-vandal-blue", "RGX 11z Pro Vandal", "rgx", "Blue", "#2f7bff"},
        {"gaia-vandal-orange", "Gaia's Vengeance Vandal", "gaia", "Orange", "#e2551d"},
        {"gaia-vandal-white", "Gaia's Vengeance Vandal", "gaia", "White", "#e9ecf2"},
        {"gaia-vandal-blue", "Gaia's Vengeance Vandal", "gaia", "Blue", "#36bde9"},
        {"primordium-vandal", "Primordium Vandal", "primordium", "Base", "#c9a45a"},
        {"primordium-vandal-cobalt", "Primordium Vandal", "primordium", "Cobalt", "#3e64d8"},
        {"kuronami-vandal-standard", "Kuronami Vandal", "kuronami-vandal", "Standard", "#306a93"},
        {"kuronami-vandal-black-red", "Kuronami Vandal", "kuronami-vandal", "Black", "#8f343b"},
        {"prime-vandal", "Prime Vandal", "prime-vandal", "Standard", "#4f5dff"},
        {"prime-vandal-orange", "Prime Vandal", "prime-vandal", "Orange", "#e86a33"},
        {"prime-vandal-blue", "Prime Vandal", "prime-vandal", "Blue", "#3fff99"},
        {"prime-vandal-yellow", "Prime Vandal", "prime-vandal", "Yellow", "#f4d654"},
        {"singularity-vandal", "Singularity Vandal", "", "", ""},
        {"rogue-vandal-white", "Rogue Vandal", "rogue-vandal", "White", "#e9eef2"},
        {"rogue-vandal", "Rogue Vandal", "rogue-vandal", "Standard", "#26282c"},
        {"evori-vandal-pink", "Evori Dreamwings Vandal", "evori-vandal", "Pink", "#f0a6d8"},
        {"solarstride-vandal-blue", "Solarstride Vandal", "solarstride-vandal", "Blue", "#4b55c8"},
        {"solarstride-vandal-purple", "Solarstride Vandal",
         "solarstride-vandal", "Purple", "#d8338f"},
    });
    make_weapon("phantom", "Phantom", "default", {
        {"default", "Phantom", "", "", ""},
        {"blastx-phantom", "BlastX Phantom", "", "", ""},
        {"oni-phantom", "Oni Phantom", "", "", ""},
        {"mystbloom-phantom", "Mystbloom Phantom", "mystbloom-phantom", "Pink", "#e86fb4"},
        {"mystbloom-phantom-blue", "Mystbloom Phantom", "mystbloom-phantom", "Blue", "#4f8ff7"},
        {"mystbloom-phantom-orange", "Mystbloom Phantom", "mystbloom-phantom", "Orange", "#f08a3c"},
        {"mystbloom-phantom-purple", "Mystbloom Phantom", "mystbloom-phantom", "Purple", "#9d62e8"},
        {"recon-phantom", "Recon Phantom", "recon", "Base", "#d9cfb4"},
        {"recon-phantom-red", "Recon Phantom", "recon", "Red Camo", "#b8303a"},
        {"helix-phantom-purple", "Helix Phantom", "", "", ""},
    });
    make_weapon("sheriff", "Sheriff", "default", {
        {"default", "Sheriff", "", "", ""},
        {"singularity-sheriff", "Singularity Sheriff", "", "", ""},
        {"arcane-sheriff", "Arcane Sheriff", "", "", ""},
        {"kuronami-sheriff-white", "Kuronami Sheriff", "kuronami-sheriff", "White", "#e8edf0"},
        {"kuronami-sheriff-black-red", "Kuronami Sheriff",
         "kuronami-sheriff", "Black/Red", "#54272d"},
    });
    make_weapon("guardian", "Guardian", "default", {
        {"default", "Guardian", "", "", ""},
        {"prime-guardian", "Prime Guardian", "", "", ""},
    });
    make_weapon("operator", "Operator", "default", {
        {"default", "Operator", "", "", ""},
        {"rogue-operator", "Rogue Operator", "", "", ""},
    });
    make_weapon("ghost", "Ghost", "default", {
        {"default", "Ghost", "", "", ""},
        {"smite-ghost", "Smite Ghost", "", "", ""},
        {"phaseguard-ghost", "Phaseguard Ghost", "", "Blue", ""},
    });
    make_weapon("bandit", "Bandit", "default", {
        {"default", "Bandit", "", "", ""},
    });
    make_weapon("melee", "Melee", "default", {
        {"default", "Tactical Knife", "", "", ""},
        {"blackmarket-butterfly", "Black Market Butterfly Knife", "", "", ""},
        {"prime-axe", "Prime Axe", "", "", ""},
        {"soulstrife", "Soulstrife Scythe", "", "", ""},
        {"kuronami", "Kuronami no Yaiba", "", "", ""},
        {"xenohunter-knife", "Xenohunter Knife", "", "", ""},
        {"champions-2024-blade", "Champions 2024 Blade", "", "", ""},
        {"vct-2026-sigil-standard", "VCT 2026 Sigil", "vct-2026-sigil", "Standard", "#ebd2a2"},
        {"vct-2026-sigil-standard-mvp", "VCT 2026 Sigil", "vct-2026-sigil", "Standard MVP", ""},
        {"vct-2026-sigil-purple-red", "VCT 2026 Sigil", "vct-2026-sigil", "CN", "#a72c64"},
        {"vct-2026-sigil-purple-red-mvp", "VCT 2026 Sigil", "vct-2026-sigil", "CN MVP", ""},
        {"vct-2026-sigil-pacific", "VCT 2026 Sigil", "vct-2026-sigil", "Pacific", "#1ebca8"},
        {"vct-2026-sigil-pacific-mvp", "VCT 2026 Sigil", "vct-2026-sigil", "Pacific MVP", ""},
        {"vct-2026-sigil-americas", "VCT 2026 Sigil", "vct-2026-sigil", "Americas", "#dd542b"},
        {"vct-2026-sigil-americas-mvp", "VCT 2026 Sigil", "vct-2026-sigil", "Americas MVP", ""},
        {"vct-2026-sigil-green", "VCT 2026 Sigil", "vct-2026-sigil", "EMEA", "#87b623"},
        {"vct-2026-sigil-green-mvp", "VCT 2026 Sigil", "vct-2026-sigil", "EMEA MVP", ""},
        {"vct-2025-karambit-standard", "VCT 2025 Karambit",
         "vct-2025-karambit", "Standard", "#d7c295"},
        {"vct-2025-karambit-standard-mvp", "VCT 2025 Karambit",
         "vct-2025-karambit", "Standard MVP", ""},
        {"vct-2025-karambit-cn", "VCT 2025 Karambit", "vct-2025-karambit", "CN", "#a72c64"},
        {"vct-2025-karambit-cn-mvp", "VCT 2025 Karambit", "vct-2025-karambit", "CN MVP", ""},
        {"vct-2025-karambit-pacific", "VCT 2025 Karambit",
         "vct-2025-karambit", "Pacific", "#1ea7b8"},
        {"vct-2025-karambit-pacific-mvp", "VCT 2025 Karambit",
         "vct-2025-karambit", "Pacific MVP", ""},
        {"vct-2025-karambit-americas", "VCT 2025 Karambit",
         "vct-2025-karambit", "Americas", "#c2402a"},
        {"vct-2025-karambit-americas-mvp", "VCT 2025 Karambit",
         "vct-2025-karambit", "Americas MVP", ""},
        {"vct-2025-karambit-emea", "VCT 2025 Karambit", "vct-2025-karambit", "EMEA", "#87a06a"},
        {"vct-2025-karambit-emea-mvp", "VCT 2025 Karambit", "vct-2025-karambit", "EMEA MVP", ""},
        {"naru-kami", "Kuronami Naru-Kami", "naru-kami", "Standard", "#2d6cff"},
        {"naru-kami-purple", "Kuronami Naru-Kami", "naru-kami", "Purple", "#5b4bd6"},
        {"naru-kami-white", "Kuronami Naru-Kami", "naru-kami", "White", "#d9e2f2"},
        {"naru-kami-black", "Kuronami Naru-Kami", "naru-kami", "Black", "#20232b"},
        {"prime-kunai", "Prime Kunai", "prime-kunai", "Blue", "#4f63ff"},
        {"prime-kunai-orange", "Prime Kunai", "prime-kunai", "Orange", "#ff6a1f"},
        {"prime-kunai-cyan", "Prime Kunai", "prime-kunai", "Cyan", "#17e3b0"},
        {"prime-kunai-yellow", "Prime Kunai", "prime-kunai", "Yellow", "#ffc21a"},
        {"phaseguard-splitter", "Phaseguard Splitter", "phaseguard-splitter", "Orange", "#ff6817"},
        {"phaseguard-splitter-blue", "Phaseguard Splitter",
         "phaseguard-splitter", "Blue", "#2160ff"},
        {"phaseguard-splitter-black", "Phaseguard Splitter",
         "phaseguard-splitter", "Black", "#44bf2f"},
        {"phaseguard-splitter-gold", "Phaseguard Splitter",
         "phaseguard-splitter", "Gold", "#d99414"},
        {"half-life-crowbar", "Half Life Crowbar", "", "", ""},
        {"damascus-karambit", "Champions 2021 Karambit", "champions-2021-karambit", "Normal", ""},
        {"champions-2021-karambit-mvp", "Champions 2021 Karambit",
         "champions-2021-karambit", "MVP", ""},
    });

    // Merge local / VFX registry skins from data/skins/registry.json (e.g. Prelude to Chaos Vandal).
    std::error_code ec;
    const auto registry_path = data_root / "skins" / "registry.json";
    if (fs::is_regular_file(registry_path, ec)) {
        try {
            const auto doc = av::read_json(registry_path);
            if (doc.contains("skins") && doc["skins"].is_array()) {
                for (const auto& entry : doc["skins"]) {
                    const std::string weapon_id = entry.value("weapon", "");
                    const std::string family = entry.value("family", "");
                    const std::string name = entry.value("name", "");
                    if (weapon_id.empty() || name.empty() || !entry.contains("variants") ||
                        !entry["variants"].is_array()) {
                        continue;
                    }
                    auto it = std::ranges::find(catalog.weapons, weapon_id, &WeaponCollection::id);
                    if (it == catalog.weapons.end()) {
                        if (!av::sim::buy_is_gun(weapon_id)) continue;
                        const auto label = av::sim::buy_name(weapon_id);
                        make_weapon(weapon_id, label, "default", {{"default", label, "", "", ""}});
                        it = std::prev(catalog.weapons.end());
                    }
                    for (const auto& variant : entry["variants"]) {
                        const std::string id = variant.value("id", "");
                        if (id.empty()) {
                            continue;
                        }
                        if (std::ranges::any_of(it->skins, [&](const SkinItem& s) { return s.matches(id); })) {
                            continue;
                        }
                        if (family != "ruined-king-blade" &&
                            collection_model_pack(data_root, weapon_id, id).empty()) {
                            continue;
                        }
                        SkinItem item;
                        item.id = id;
                        item.name = name;
                        item.family = family;
                        item.variant = variant.value("label", "");
                        item.swatch = variant.value("swatch", "");
                        item.local_vfx = true;
                        const auto alias = variant.value("collection_alias", "");
                        const auto legacy = std::ranges::find(it->skins, alias, &SkinItem::id);
                        const bool replaces_legacy = !alias.empty() && legacy != it->skins.end() && !legacy->local_vfx;
                        const std::string legacy_family = replaces_legacy ? legacy->family : "";
                        for (auto& sibling : it->skins) {
                            if (!sibling.local_vfx && (sibling.name == name ||
                                (!legacy_family.empty() && sibling.family == legacy_family))) {
                                sibling.family = family;
                            }
                        }
                        if (!replaces_legacy) {
                            add_skin(*it, std::move(item));
                            continue;
                        }
                        item.legacy_id = legacy->id;
                        if (item.swatch.empty()) item.swatch = legacy->swatch;
                        const auto old_index = legacy - it->skins.begin();
                        add_skin(*it, std::move(item));
                        auto& replacement = it->skins[old_index];
                        if (it->skins.back().image_asset.empty())
                            it->skins.back().image_asset = std::move(replacement.image_asset);
                        replacement = std::move(it->skins.back());
                        it->skins.pop_back();
                    }
                }
            }
        } catch (const std::exception&) {
            // Leave the base catalog intact if registry.json is invalid.
        }
    }

    for (const auto& group : av::sim::buy_groups()) {
        for (const auto id : group.items) {
            if (!av::sim::buy_is_gun(id) || catalog.find_weapon(id) ||
                collection_model_pack(data_root, id, "default").empty()) continue;
            const auto label = av::sim::buy_name(id);
            make_weapon(std::string(id), label, "default", {{"default", label, "", "", ""}});
        }
    }
    std::erase_if(catalog.weapons, [](const WeaponCollection& weapon) {
        return weapon.skins.size() == 1 && weapon.skins.front().id == "default" &&
            !weapon.skins.front().has_pack;
    });

    catalog.agents = {
        {"jett", "Jett", "Duelist", "/local/loading/faces/jett.png", {
            {"ability3", "Tailwind"}, {"ability2", "Updraft"},
            {"ability1", "Cloudburst"}, {"ultimate", "Blade Storm"},
        }},
        {"neon", "Neon", "Duelist", "/local/loading/faces/neon.png", {
            {"ability3", "High Gear"}, {"ads", "Slide"},
        }},
        {"chamber", "Chamber", "Sentinel", "/local/loading/faces/chamber.png", {
            {"ability2", "Headhunter"}, {"ultimate", "Tour de Force"},
        }},
        {"reyna", "Reyna", "Duelist", "/local/loading/faces/reyna.png", {
            {"ability2", "Devour"}, {"ability3", "Dismiss"},
        }},
        {"iso", "Iso", "Duelist", "/local/loading/faces/iso.png", {
            {"ability3", "Double Tap"},
        }},
        {"raze", "Raze", "Duelist", "/local/loading/faces/raze.png", {
            {"ability2", "Blast Pack"}, {"ultimate", "Showstopper"},
        }},
        {"hush", "Hush", "Duelist", "/local/loading/faces/hush.png", {
            {"ability1", "Flow"}, {"ability2", "Flashbulb"},
            {"ability3", "Displacement"}, {"ultimate", "Suspension"},
        }},
    };
    return catalog;
}

const WeaponCollection* CollectionCatalog::find_weapon(std::string_view id) const
{
    for (const auto& weapon : weapons) {
        if (weapon.id == id) {
            return &weapon;
        }
    }
    return nullptr;
}

const AgentInfo* CollectionCatalog::find_agent(std::string_view id) const
{
    for (const auto& agent : agents) {
        if (agent.id == id) {
            return &agent;
        }
    }
    return nullptr;
}

}
