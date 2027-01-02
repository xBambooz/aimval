#include "player_screens.hpp"
#include "equipment_icons.hpp"
#include "duel_preview.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/gun_buddy.hpp"
#include "av/core/json.hpp"

#include <RmlUi/Core.h>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <format>
#include <vector>

namespace aimval {
namespace {

std::string resolve_key_label(const nlohmann::json& binds, std::string_view action)
{
    if (action == "ads") {
        return "Right-click";
    }
    const auto it = binds.find(std::string(action));
    if (it != binds.end() && it->is_array()) {
        for (const auto& entry : *it) {
            if (entry.is_number_integer() && entry.get<unsigned>() > 0) {
                return format_keybind_code(entry.get<unsigned>());
            }
        }
    }
    return "Unbound";
}

}

void PlayerScreens::update_home_loadout()
{
    std::string art;
    std::string content;
    const auto* weapon = catalog_.find_weapon(collection_tab_);
    if (!weapon) weapon = catalog_.find_weapon("vandal");
    const SkinItem* skin = nullptr;
    if (weapon && !weapon->skins.empty()) {
        const auto equipped = menus_.ui_prefs_.equipped_skin(weapon->id);
        const auto it = std::ranges::find_if(weapon->skins, [&](const SkinItem& item) { return item.matches(equipped); });
        skin = it == weapon->skins.end() ? &weapon->skins.front() : &*it;
    }
    std::string cycling = "<button class='es-control home-arrow' disabled='' aria-label='Previous skin'><span class='menu-chevron menu-chevron-left' aria-hidden='true'></span></button>"
                          "<button class='es-control home-arrow' disabled='' aria-label='Next skin'><span class='menu-chevron' aria-hidden='true'></span></button>";
    if (skin) {
        if (!skin->image_asset.empty() && ui_.has_asset(skin->image_asset.substr(1)))
            art = std::format("<div class='home-skin-image' style='decorator: image({} contain)'/>",
                              markup(skin->image_asset));
        content += std::format("<div class='home-skin-details'><div class='home-skin-name'><strong>{}</strong>"
                               "<span class='es-muted'>{}</span></div>",
                               markup(skin->name), skin->variant.empty() ? t("Default") : markup(skin->variant));
        std::vector<const SkinItem*> families;
        std::string swatches;
        for (const auto& item : weapon->skins) {
            if (std::ranges::none_of(families, [&](const auto* family) {
                    return item.family.empty() ? family->id == item.id : family->family == item.family;
                })) families.push_back(&item);
            if (skin->family.empty() || item.family != skin->family || item.swatch.empty()) continue;
            swatches += std::format("<button class='home-swatch {}' action='home-equip' value='{}' style='background-color:{}' aria-label='{}'></button>",
                item.id == skin->id ? "es-red-line" : "es-line", markup(item.id), markup(item.swatch), markup(item.variant));
        }
        if (!swatches.empty()) content += "<div class='home-swatches'>" + swatches + "</div>";
        content += "</div>";
        const auto current = std::ranges::find_if(families, [&](const auto* family) {
            return skin->family.empty() ? family->id == skin->id : family->family == skin->family;
        });
        if (families.size() > 1 && current != families.end()) {
            const auto index = static_cast<std::size_t>(current - families.begin());
            cycling = std::format("<button class='es-control home-arrow' action='home-equip' value='{}' aria-label='Previous skin'><span class='menu-chevron menu-chevron-left' aria-hidden='true'></span></button>"
                                  "<button class='es-control home-arrow' action='home-equip' value='{}' aria-label='Next skin'><span class='menu-chevron' aria-hidden='true'></span></button>",
                                  markup(families[(index + families.size() - 1) % families.size()]->id),
                                  markup(families[(index + 1) % families.size()]->id));
        }
    }
    if (skin_clips_.is_null()) {
        skin_clips_ = nlohmann::json::object();
        try {
            if (const auto path = av::FileLayers::upward(data_).resolve("ui/menu/skins/index.json"))
                skin_clips_ = av::read_json(*path);
        } catch (const std::exception&) {
            // Without the list the skin stands in front of the armory.
        }
    }
    std::string clip;
    if (skin) {
        clip = skin_clips_.value(weapon->id + "--" + skin->id, "");
        if (clip.empty() && !skin->legacy_id.empty())
            clip = skin_clips_.value(weapon->id + "--" + skin->legacy_id, "");
    }
    if (!clip.empty()) clip = "ui/menu/skins/" + clip + ".mp4";
    const bool own = !clip.empty() && ui_.has_asset(clip);
    auto* video = document_->GetElementById("home-loadout-clip");
    video->SetAttribute("src", own ? "/" + clip : "/ui/menu/home/motion-loadout.mp4");
    video->SetClass("home-skin-clip", own);
    set_text(document_, "home-loadout-art", art);
    set_text(document_, "home-loadout-detail", content + "<div class='home-tools'>"
        "<button class='es-control' action='collection'>Open collection</button>" + cycling + "</div>");
}

void PlayerScreens::update_collection()
{
    const bool practice = menus_.return_to_ == Screen::pause;
    auto* strip = document_->GetElementById("col-tiles");
    const auto scroll = strip->GetScrollTop();
    const auto set_tiles = [&](const std::string& rml) {
        if (set_text_if_changed(*strip, rml)) strip->SetScrollTop(scroll);
    };
    document_->SetClass("collection-practice", practice);
    for (const char* id : {"nav-creator", "nav-online", "nav-calibration", "nav-settings", "nav-quit"}) {
        if (auto* nav = document_->GetElementById(id)) {
            if (practice) nav->SetProperty("display", "none");
            else nav->RemoveProperty("display");
        }
    }
    set_text(document_, "nav-lobby-l", t(practice ? "Back" : "VALORANT Training"));
    const auto face = [&](std::string_view id, std::string_view label) {
        const auto icon = std::format("ui/hud/killfeed/weapons/{}.png", weapon_silhouette_id(id));
        return (has_asset(icon) ? std::format("<img src='/{}'/>", icon) : std::string{}) +
            "<span>" + t(label) + "</span>";
    };
    auto* options = document_->GetElementById("col-weapon-options");
    std::string choices;
    const auto add_choice = [&](std::string_view id, std::string_view label) {
        choices += std::format("<button action='col-weapon-pick' field='{}' class='es-control col-picker {}'>{}</button>",
            id, collection_tab_ == id ? "es-red-wash" : "", face(id, label));
    };
    for (const auto& weapon : catalog_.weapons) add_choice(weapon.id, weapon.label);
    if (!practice) add_choice("agents", "Agents");
    add_choice("buddies", "Buddies");
    if (set_text_if_changed(*options, choices)) {
        const auto* weapon = catalog_.find_weapon(collection_tab_);
        const auto label = weapon ? weapon->label : collection_tab_ == "buddies" ? "Buddies" : "Agents";
        set_text(document_, "collection-weapon", face(collection_tab_, label) +
                 "<span class='col-picker-arrow'></span>");
    }

    if (collection_tab_ == "buddies") {
        constexpr const char* weapons[] = {"ghost", "sheriff", "vandal", "phantom", "guardian", "operator"};
        constexpr const char* ids[] = {"none", "immortal", "radiant", "midnight"};
        constexpr const char* names[] = {"None", "Immortal", "Radiant", "Midnight Jade"};
        struct Variant { const char* id; const char* label; const char* swatch; };
        constexpr Variant mj_variants[] = {
            {"midnight", "Misumiiin's", "#c3cbd9"},
            {"midnight-original", "Original", "#2f6bd8"},
            {"midnight-red", "Red", "#d93445"},
            {"midnight-purple", "Purple", "#9a55ea"},
            {"midnight-purple-aura", "Purple Aura", "#4c2882"},
        };
        const auto is_mj = [](const std::string& id) { return av::is_midnight_jade_buddy(id); };
        if (collection_preview_id_ != "none" && collection_preview_id_ != "immortal" &&
            collection_preview_id_ != "radiant" && !is_mj(collection_preview_id_))
            collection_preview_id_ = "none";
        const bool signed_in = workshop_session_ && workshop_session_->account_id && !workshop_session_->account_id->empty();
        const av::workshop::WorkshopSession empty_session{};
        const auto& active_session = signed_in ? *workshop_session_ : empty_session;
        const auto equipped = av::workshop::equipped_buddy(active_session, menus_.ui_prefs_.buddy_selections, collection_buddy_weapon_);
        const std::string preview_family = is_mj(collection_preview_id_) ? "midnight" : collection_preview_id_;
        const std::string equipped_family = is_mj(equipped) ? "midnight" : equipped;
        std::string guns;
        for (const auto* id : weapons) {
            const auto* weapon = catalog_.find_weapon(id);
            guns += std::format("<button action='col-buddy-weapon' field='{}' class='col-variant-btn {}'>{}</button>", id,
                                collection_buddy_weapon_ == id ? "es-primary" : "es-control", weapon ? t(weapon->label) : id);
        }
        std::string tiles;
        for (int i = 0; i < 4; ++i) {
            const bool is_free = (i == 0 || i == 3);
            const bool unlocked = is_free || (signed_in && std::any_of(workshop_session_->buddies.begin(), workshop_session_->buddies.end(),
                [&](const auto& award) { return award.id == ids[i]; }));
            const bool is_eq = equipped_family == ids[i];
            const std::string img = (i == 3 && ui_.has_asset("ui/gun-buddy-midnight-icon.png"))
                ? "<img class='mj-tile-img' src='/ui/gun-buddy-midnight-icon.png'/>" : "";
            tiles += std::format("<button action='col-pick' field='{}' class='col-tile es-control {} {}'><span class='col-tile-name {}'>{}</span><span class='col-tile-tag'>{}</span>{}<span class='col-buddy-requirement es-muted'>{}</span></button>",
                                 ids[i], preview_family == ids[i] ? "es-red-line es-red-wash" : "es-line", i == 3 ? "mj-tile" : "",
                                 i == 3 ? "mj-title" : "es-text", names[i],
                                 !unlocked ? t("Locked") : is_eq ? t("Equipped") : (i == 3 ? "Free" : ""), img,
                                 i == 1 ? "Top 10, 30 players" : i == 2 ? "First place, 30 players" : i == 3 ? "by developer xyllenn" : "No buddy");
        }
        const bool preview_is_mj = is_mj(collection_preview_id_);
        const bool unlocked = preview_family == "none" || preview_is_mj || (signed_in && std::any_of(workshop_session_->buddies.begin(), workshop_session_->buddies.end(),
            [&](const auto& award) { return award.id == preview_family; }));
        std::string title_html = preview_is_mj ? "<span class='mj-title'>Midnight Jade</span>"
            : std::string(t(preview_family == "immortal" ? "Immortal" : preview_family == "radiant" ? "Radiant" : "None"));
        std::string swatches_html;
        if (preview_is_mj) {
            std::string cur_label = "Misumiiin's";
            for (const auto& v : mj_variants) {
                if (collection_preview_id_ == v.id) cur_label = v.label;
                swatches_html += std::format(
                    "<button action='col-pick' field='{}' class='col-swatch-btn {}' style='background-color:{};'></button>",
                    v.id, collection_preview_id_ == v.id ? "es-red-line" : "es-line", v.swatch);
            }
            swatches_html = std::format("<p class='mj-note'>Variant: {}</p><div class='col-variants'>{}</div>", cur_label, swatches_html);
        }
        set_text(document_, "col-title", "Buddies");
        std::string preview_rml;
        if (preview_is_mj && ui_.has_asset("ui/gun-buddy-midnight-icon.png")) {
            preview_rml = "<img class='mj-hero' src='/ui/gun-buddy-midnight-icon.png'/>";
        } else if (const auto* weapon = catalog_.find_weapon(collection_buddy_weapon_)) {
            const auto skin_id = menus_.ui_prefs_.equipped_skin(weapon->id);
            const auto skin = std::find_if(weapon->skins.begin(), weapon->skins.end(),
                [&](const auto& item) { return item.matches(skin_id); });
            const auto* preview = skin != weapon->skins.end() ? &*skin : weapon->skins.empty() ? nullptr : &weapon->skins.front();
            if (preview && !preview->image_asset.empty() && ui_.has_asset(preview->image_asset.substr(1)))
                preview_rml = std::format("<img class='col-hero' src='{}'/>", markup(preview->image_asset));
            else if (preview)
                preview_rml = std::format("<div class='col-fallback-card es-raised es-line'><h2 class='es-text'>{}</h2><span class='es-muted'>{}</span></div>", markup(preview->name), t(weapon->label));
        }
        set_text(document_, "col-preview", preview_rml);
        const bool can_equip = unlocked && equipped != collection_preview_id_;
        const char* equip_label = !unlocked ? (signed_in ? "Locked" : "Sign in") : equipped == collection_preview_id_ ? "Equipped" : "Equip";
        const char* rules_class = preview_is_mj ? "mj-note" : "col-buddy-rules es-muted";
        const char* rules_text = preview_is_mj
            ? ""
            : "Immortal: top 10 in a ranked season with at least 30 players.<br/>Radiant: first in a ranked season with at least 30 players.";
        const std::string rules_html = preview_is_mj ? std::string{} : std::format(
            "<p class='{}'>{}{}</p>", rules_class, rules_text,
            (signed_in || preview_is_mj || preview_family == "none") ? "" : "<br/>Sign in through Workshop to use earned buddies.");
        const std::string head_html = preview_is_mj
            ? std::format("<div class='mj-head'><h2>{}</h2><p class='mj-credit'>Thank you for your support &lt;3<br/>by developer <span action='mj-author' class='mj-author-link'><span class='mj-silver mj-author'>xyllenn</span><span class='mj-badge'>?</span></span></p></div>", title_html)
            : std::format("<h2>{}</h2>", title_html);
        set_text(document_, "col-info", std::format(
            "{}<div class='col-variants'>{}</div>{}<div class='col-actions'>"
            "<button action='col-buddy-equip' class='col-equip {}' {}>{}</button>"
            "<button action='col-buddy-all' class='col-equip es-control {}' {}>{}</button></div>{}",
            head_html, guns, swatches_html,
            can_equip ? "es-primary" : "es-control col-buddy-disabled", can_equip ? "" : "disabled", t(equip_label),
            unlocked ? "" : "col-buddy-disabled",
            unlocked ? "" : "disabled", t("Apply to all"),
            rules_html));
        set_tiles(tiles);
        return;
    }

    if (collection_tab_ == "agents") {
        const auto* current_agent = catalog_.find_agent(menus_.ui_prefs_.agent);
        const auto* preview_agent = catalog_.find_agent(collection_preview_id_);
        if (!preview_agent) {
            preview_agent = current_agent ? current_agent : &catalog_.agents.front();
            collection_preview_id_ = preview_agent->id;
        }
        const bool is_equipped = preview_agent->id == menus_.ui_prefs_.agent;
        std::string preview_rml;
        if (ui_.has_asset(preview_agent->face_asset.substr(1))) {
            preview_rml = std::format("<img class='col-hero-face es-line' src='{}'/>",
                                      markup(preview_agent->face_asset));
        }
        preview_rml += std::format("<h2 class='es-text'>{}</h2>", markup(preview_agent->name));
        set_text(document_, "col-preview", preview_rml);

        std::string kit_rml;
        for (const auto& item : preview_agent->kit) {
            kit_rml += std::format(
                "<span class='ap-kit-pill es-raised es-line'>"
                "<span class='inline es-red-2' style='margin-right:4px;'>{}</span>{}</span>",
                markup(resolve_key_label(menus_.settings_.binds, item.action)),
                t(item.label));
        }
        const std::string info_rml = std::format(
            "<h2>{}</h2>"
            "<span class='es-muted'>{}</span>"
            "<div class='ap-kit'>{}</div>"
            "<button action='col-equip-agent' field='{}' class='col-equip {}' {}>{}</button>",
            markup(preview_agent->name), t(preview_agent->role), kit_rml,
            markup(preview_agent->id), is_equipped ? "es-green-wash" : "es-primary",
            is_equipped ? "disabled" : "", t(is_equipped ? "Equipped" : "Equip"));
        set_text(document_, "col-info", info_rml);

        std::string tiles_rml;
        for (const auto& agent : catalog_.agents) {
            const bool sel = agent.id == preview_agent->id;
            const bool eq = agent.id == menus_.ui_prefs_.agent;
            tiles_rml += std::format(
                "<button action='col-pick' field='{}' class='col-tile es-control {}'>"
                "{}"
                "<span class='col-tile-name es-text'>{}</span>"
                "{}"
                "</button>",
                markup(agent.id), sel ? "es-red-line es-red-wash" : "es-line",
                ui_.has_asset(agent.face_asset.substr(1))
                    ? std::format("<img class='col-tile-face' src='{}'/>", markup(agent.face_asset))
                    : std::format("<span class='es-muted'>{}</span>", t(agent.role)),
                markup(agent.name),
                eq ? std::format("<span class='col-tile-tag es-green-wash'>{}</span>", t("Equipped"))
                   : "");
        }
        set_tiles(tiles_rml);
        return;
    }

    const auto* weapon = catalog_.find_weapon(collection_tab_);
    if (!weapon) {
        weapon = &catalog_.weapons.front();
        collection_tab_ = weapon->id;
    }
    const std::string equipped_id = menus_.ui_prefs_.equipped_skin(weapon->id);
    const SkinItem* preview = nullptr;
    for (const auto& s : weapon->skins) {
        if (s.matches(collection_preview_id_)) {
            preview = &s;
            break;
        }
    }
    if (!preview) {
        for (const auto& s : weapon->skins) {
            if (s.matches(equipped_id)) {
                preview = &s;
                break;
            }
        }
    }
    if (!preview && !weapon->skins.empty()) {
        preview = &weapon->skins.front();
    }
    if (!preview) {
        return;
    }
    collection_preview_id_ = preview->id;
    const bool is_equipped = preview->matches(equipped_id);

    std::string preview_rml;
    if (!preview->image_asset.empty() && ui_.has_asset(preview->image_asset.substr(1))) {
        preview_rml = std::format("<img class='col-hero' src='{}'/>", markup(preview->image_asset));
    } else {
        const std::string swatch_style = !preview->swatch.empty()
            ? std::format("background-color:{};", markup(preview->swatch)) : "";
        preview_rml = std::format(
            "<div class='col-fallback-card es-raised es-line'>"
            "<h2 class='es-text'>{}</h2>"
            "{}"
            "<span class='es-muted'>{}</span>"
            "</div>",
            markup(preview->name),
            swatch_style.empty() ? "" : std::format("<div class='col-swatch-bar es-line' style='{}'></div>", swatch_style),
            preview->variant.empty() ? t(weapon->label) : markup(preview->variant));
    }
    set_text(document_, "col-preview", preview_rml);

    std::string variants_rml;
    if (!preview->family.empty()) {
        for (const auto& s : weapon->skins) {
            if (s.family != preview->family) {
                continue;
            }
            const bool active = s.id == preview->id;
            const auto chroma = "ui/menu/collection/" + weapon->id + "--" + s.id + "-chroma.png";
            const bool image = ui_.has_asset(chroma);
            if (image || !s.swatch.empty()) {
                variants_rml += std::format(
                    "<button action='col-pick' field='{}' class='col-swatch-btn {}' aria-label='{}' style='{}'>{}</button>",
                    markup(s.id), active ? "es-red-line" : "es-line", markup(s.variant),
                    s.swatch.empty() ? std::string{} : "background-color:" + markup(s.swatch),
                    image ? std::format("<img src='/{}'/>", markup(chroma)) : std::string{});
            } else {
                variants_rml += std::format(
                    "<button action='col-pick' field='{}' class='col-variant-btn es-control {}'>{}</button>",
                    markup(s.id), active ? "es-red-wash" : "", markup(s.variant));
            }
        }
    }

    // No status line under the name (hard ban); the swatches already show the variant.
    const std::string info_rml = std::format(
        "<h2>{}</h2>"
        "{}"
        "<div class='col-actions'><button action='col-equip' field='{}' class='col-equip {}' {}>{}</button>{}</div>",
        markup(preview->name),
        variants_rml.empty() ? "" : std::format("<div class='col-variants'>{}</div>", variants_rml),
        markup(preview->id), is_equipped ? "es-control es-green-wash" : "es-primary",
        is_equipped ? "disabled" : "", t(is_equipped ? "Equipped" : "Equip"),
        !preview->image_asset.empty() ? "<button action='col-inspect-open' class='es-control'>Inspect</button>" : "");
    set_text(document_, "col-title", t(weapon->label));
    set_text(document_, "col-info", info_rml);

    // One tile per family (matching app/collection.js:94-103).
    std::vector<std::vector<const SkinItem*>> groups;
    for (const auto& s : weapon->skins) {
        if (s.family.empty()) {
            groups.push_back({&s});
            continue;
        }
        bool added = false;
        for (auto& g : groups) {
            if (g.front()->family == s.family) {
                g.push_back(&s);
                added = true;
                break;
            }
        }
        if (!added) {
            groups.push_back({&s});
        }
    }
    std::string tiles_rml;
    for (const auto& group : groups) {
        const SkinItem* shown = group.front();
        bool sel = false;
        bool eq = false;
        for (const auto* s : group) {
            if (s->id == preview->id) {
                sel = true;
                shown = s;
            }
            if (s->matches(equipped_id)) {
                eq = true;
                if (!sel) {
                    shown = s;
                }
            }
        }
        std::string thumb;
        if (!shown->image_asset.empty() && ui_.has_asset(shown->image_asset.substr(1))) {
            thumb = std::format("<div class='col-skin-art' style='decorator: image({} contain)'></div>",
                                markup(shown->image_asset));
        } else {
            const std::string bar = !shown->swatch.empty()
                ? std::format("<div class='col-swatch-bar es-line' style='background-color:{};'></div>",
                              markup(shown->swatch))
                : std::format("<span class='es-muted'>{}</span>", t(weapon->label));
            thumb = "<div class='col-skin-art'>" + bar + "</div>";
        }
        tiles_rml += std::format(
            "<button action='col-pick' field='{}' class='col-tile col-skin-tile es-control {}'>"
            "{}<div class='col-tile-line'><span class='col-tile-name es-text'>{}</span>{}</div></button>",
            markup(shown->id), sel ? "es-red-line es-red-wash" : "es-line",
            thumb, markup(group.front()->name),
            eq ? std::format("<span class='col-tile-tag es-green'>{}</span>", t("Equipped")) : "");
    }
    set_tiles(tiles_rml);
}

bool PlayerScreens::handle_collection_action(const std::string& action, Rml::Element* element)
{
    const std::string field = element->GetAttribute<Rml::String>("field", {});
    if (action == "col-weapon-toggle" || action == "col-weapon-pick") {
        auto* options = document_->GetElementById("col-weapon-options");
        const bool open = action == "col-weapon-toggle" && options->IsClassSet("hidden");
        options->SetClass("hidden", !open);
        document_->GetElementById("collection-weapon")->SetAttribute("aria-expanded", open ? "true" : "false");
        if (action == "col-weapon-pick" && field != collection_tab_) {
            collection_tab_ = field;
            collection_preview_id_.clear();
            document_->GetElementById("col-tiles")->SetScrollTop(0);
        }
        return true;
    }
    if (action == "col-inspect-open" || action == "col-inspect-close") {
        const bool open = action == "col-inspect-open";
        document_->GetElementById("col-inspect")->SetClass("hidden", !open);
        if (open) set_text(document_, "col-inspect-content", document_->GetElementById("col-preview")->GetInnerRML());
        return true;
    }
    if (action == "mj-author") {
        ShellExecuteA(nullptr, "open", "https://github.com/xyllenn", nullptr, nullptr, SW_SHOWNORMAL);
        return true;
    }
    if (action == "col-buddy-weapon") {
        for (const auto* id : {"ghost", "sheriff", "vandal", "phantom", "guardian", "operator"}) {
            if (field == id) { collection_buddy_weapon_ = field; return true; }
        }
        return false;
    }
    if ((action == "col-buddy-equip" || action == "col-buddy-all") && collection_tab_ == "buddies") {
        const av::workshop::WorkshopSession empty_session{};
        const auto& active = workshop_session_ ? *workshop_session_ : empty_session;
        if (av::workshop::equip_buddy(active, menus_.ui_prefs_.buddy_selections, collection_buddy_weapon_, collection_preview_id_, action == "col-buddy-all"))
            menus_.save_ui_prefs();
        return true;
    }
    if (action == "col-pick" && !field.empty()) {
        collection_preview_id_ = field;
        return true;
    }
    if (action == "col-equip" && !field.empty()) {
        if (menus_.return_to_ == Screen::pause) {
            const auto failure = t("Could not load skin in practice.");
            if (!menus_.try_practice_skin || !menus_.try_practice_skin(collection_tab_, field, failure))
                menus_.error(failure);
        } else {
            menus_.equip_collection_skin(collection_tab_, field);
        }
        return true;
    }
    if (action == "col-equip-agent" && !field.empty()) {
        if (menus_.return_to_ == Screen::pause) return true;
        menus_.ui_prefs_.agent = field;
        menus_.save_ui_prefs();
        return true;
    }
    return false;
}

void PlayerScreens::update_agent_picker()
{
    const bool remote = screen_ == Screen::server_agent_picker;
    const auto count = remote ? menus_.server_agent_options_.size() : catalog_.agents.size();
    const auto id_at = [&](size_t index) -> std::string_view {
        return remote ? std::string_view(menus_.server_agent_options_[index]) : catalog_.agents[index].id;
    };
    const auto name_at = [&](size_t index) -> std::string_view {
        return remote ? duel_agent_display_name(id_at(index)) : catalog_.agents[index].name;
    };
    const auto portrait = [&](size_t index) -> std::string {
        const auto id = id_at(index);
        const auto* agent = catalog_.find_agent(id);
        auto asset = resolve_agent_picker_portrait(id, menus_.settings_.duel_color,
            agent ? std::string_view(agent->face_asset) : std::string_view{},
            [this](std::string_view candidate) { return has_asset(candidate); });
        if (asset.empty()) return "<div class='ap-face'></div>";
        return std::format("<img class='ap-face' src='{}' aria-hidden='true'/>", markup(asset));
    };
    auto* list = document_->GetElementById("ap-list");
    if (list->GetNumChildren() != static_cast<int>(count)) {
        std::string cards;
        for (size_t i = 0; i < count; ++i) {
            const auto name = t(name_at(i));
            cards += std::format(
                "<button class='ap-card es-control' action='ap-pick' type='button' field='{}' index='{}' aria-label='{}'>"
                "{}<span class='ap-name'>{}</span></button>",
                markup(id_at(i)), i, name, portrait(i), name);
        }
        list->SetInnerRML(cards);
    }
    auto selected = count;
    for (size_t i = 0; i < count; ++i) {
        const bool picked = remote ? id_at(i) == menus_.server_agent_choice_ : i == static_cast<size_t>(agent_focus_);
        auto* card = list->GetChild(static_cast<int>(i));
        const char* pressed = picked ? "true" : "false";
        if (card->GetAttribute<Rml::String>("aria-pressed", "") != pressed)
            card->SetAttribute("aria-pressed", pressed);
        if (picked) selected = i;
    }
    std::string kit;
    if (!remote && selected < count) {
        for (const auto& item : catalog_.agents[selected].kit) {
            kit += std::format("<span class='ap-ability'><span class='inline es-red'>{}</span> {}</span>",
                markup(resolve_key_label(menus_.settings_.binds, item.action)), t(item.label));
        }
    }
    set_text_if_changed(*document_->GetElementById("ap-preview-kit"), kit);
    set_text_if_changed(*document_->GetElementById("ap-preview-art"), selected < count ? portrait(selected) : "");
    set_text_if_changed(*document_->GetElementById("ap-preview-name"),
                        selected < count ? t(name_at(selected)) : "");
    auto* confirm = document_->GetElementById("ap-confirm");
    if (selected == count) confirm->SetAttribute("disabled", "");
    else confirm->RemoveAttribute("disabled");
}

bool PlayerScreens::handle_agent_action(const std::string& action, Rml::Element* element)
{
    const bool remote = screen_ == Screen::server_agent_picker;
    if (!remote && screen_ != Screen::agent_picker) return false;
    if (action == "ap-pick") {
        if (remote) {
            const auto field = element->GetAttribute<Rml::String>("field", "");
            const auto picked = std::ranges::find(menus_.server_agent_options_, field);
            if (picked != menus_.server_agent_options_.end()) menus_.server_agent_choice_ = *picked;
        } else {
            agent_focus_ = element->GetAttribute<int>("index", agent_focus_);
        }
        update_ = true;
    } else if (action == "ap-confirm") {
        if (remote) {
            action_ = menus_.confirm_server_agent();
        } else if (agent_focus_ >= 0 && static_cast<size_t>(agent_focus_) < catalog_.agents.size()) {
            const auto& id = catalog_.agents[static_cast<size_t>(agent_focus_)].id;
            const bool changed = menus_.ui_prefs_.agent != id;
            menus_.ui_prefs_.agent = id;
            menus_.save_ui_prefs();
            action_ = changed ? MenuAction::start : MenuAction::resume;
        }
    } else if (action == "ap-back") {
        if (remote) menus_.cancel_server_agent_picker();
        else action_ = MenuAction::resume;
    } else {
        return false;
    }
    return true;
}

}
