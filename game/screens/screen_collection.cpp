#include "player_screens.hpp"

#include <RmlUi/Core.h>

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

void PlayerScreens::update_collection()
{
    const bool practice = menus_.return_to_ == Screen::pause;
    for (const char* id : {"nav-creator", "nav-online", "nav-calibration", "nav-settings", "nav-quit"}) {
        if (auto* nav = document_->GetElementById(id)) {
            if (practice) nav->SetProperty("display", "none");
            else nav->RemoveProperty("display");
        }
    }
    set_text(document_, "nav-lobby-l", t(practice ? "Back" : "VALORANT Training"));
    std::string tabs_rml;
    for (const auto& weapon : catalog_.weapons) {
        tabs_rml += std::format(
            "<button action='col-tab' field='{}' class='{}'>{}</button>",
            weapon.id, weapon.id == collection_tab_ ? "es-primary" : "es-control",
            t(weapon.label));
    }
    if (menus_.return_to_ != Screen::pause) tabs_rml += std::format(
        "<button action='col-tab' field='agents' class='{}'>{}</button>",
        collection_tab_ == "agents" ? "es-primary" : "es-control", t("Agents"));
    tabs_rml += std::format("<button action='col-tab' field='buddies' class='{}'>Buddies</button>",
                            collection_tab_ == "buddies" ? "es-primary" : "es-control");
    set_text(document_, "col-tabs", tabs_rml);

    if (collection_tab_ == "buddies") {
        constexpr const char* weapons[] = {"ghost", "sheriff", "vandal", "phantom", "guardian", "operator"};
        constexpr const char* ids[] = {"none", "immortal", "radiant"};
        constexpr const char* names[] = {"None", "Immortal", "Radiant"};
        if (collection_preview_id_ != "none" && collection_preview_id_ != "immortal" && collection_preview_id_ != "radiant")
            collection_preview_id_ = "none";
        const bool signed_in = workshop_session_ && workshop_session_->account_id && !workshop_session_->account_id->empty();
        const auto equipped = signed_in ? av::workshop::equipped_buddy(*workshop_session_, menus_.ui_prefs_.buddy_selections, collection_buddy_weapon_) : "none";
        std::string guns;
        for (const auto* id : weapons) {
            const auto* weapon = catalog_.find_weapon(id);
            guns += std::format("<button action='col-buddy-weapon' field='{}' class='col-variant-btn {}'>{}</button>", id,
                                collection_buddy_weapon_ == id ? "es-primary" : "es-control", weapon ? t(weapon->label) : id);
        }
        std::string tiles;
        for (int i = 0; i < 3; ++i) {
            const bool unlocked = i == 0 || (signed_in && std::any_of(workshop_session_->buddies.begin(), workshop_session_->buddies.end(),
                [&](const auto& award) { return award.id == ids[i]; }));
            tiles += std::format("<button action='col-pick' field='{}' class='col-tile es-control {}'><span class='col-tile-name es-text'>{}</span><span class='col-tile-tag'>{}</span><span class='col-buddy-requirement es-muted'>{}</span></button>",
                                 ids[i], collection_preview_id_ == ids[i] ? "es-red-line es-red-wash" : "es-line", names[i],
                                 !unlocked ? t("Locked") : signed_in && equipped == ids[i] ? t("Equipped") : "",
                                 i == 1 ? "Top 10, 30 players" : i == 2 ? "First place, 30 players" : "No buddy");
        }
        const bool unlocked = collection_preview_id_ == "none" || (signed_in && std::any_of(workshop_session_->buddies.begin(), workshop_session_->buddies.end(),
            [&](const auto& award) { return award.id == collection_preview_id_; }));
        const char* name = collection_preview_id_ == "immortal" ? "Immortal" : collection_preview_id_ == "radiant" ? "Radiant" : "None";
        set_text(document_, "col-title", "Buddies");
        std::string preview_rml;
        if (const auto* weapon = catalog_.find_weapon(collection_buddy_weapon_)) {
            const auto skin_id = menus_.ui_prefs_.equipped_skin(weapon->id);
            const auto skin = std::find_if(weapon->skins.begin(), weapon->skins.end(),
                [&](const auto& item) { return item.id == skin_id; });
            const auto* preview = skin != weapon->skins.end() ? &*skin : weapon->skins.empty() ? nullptr : &weapon->skins.front();
            if (preview && !preview->image_asset.empty() && ui_.has_asset(preview->image_asset.substr(1)))
                preview_rml = std::format("<img class='col-hero' src='{}'/>", markup(preview->image_asset));
            else if (preview)
                preview_rml = std::format("<div class='col-fallback-card es-raised es-line'><h2 class='es-text'>{}</h2><span class='es-muted'>{}</span></div>", markup(preview->name), t(weapon->label));
        }
        set_text(document_, "col-preview", preview_rml);
        const bool can_equip = signed_in && unlocked && equipped != collection_preview_id_;
        const char* equip_label = !signed_in ? "Sign in" : !unlocked ? "Locked" : equipped == collection_preview_id_ ? "Equipped" : "Equip";
        set_text(document_, "col-info", std::format(
            "<h2>{}</h2><div class='col-variants'>{}</div><p>Immortal: top 10 in a ranked season with at least 30 players.<br/>Radiant: first in a ranked season with at least 30 players.</p>{}"
            "<button action='col-buddy-equip' class='col-equip {}' {}>{}</button>"
            "<button action='col-buddy-all' class='col-equip es-control {}' {}>{}</button>",
            t(name), guns, signed_in ? "" : "<p>Sign in through Workshop to use earned buddies.</p>",
            can_equip ? "es-primary" : "es-control col-buddy-disabled", can_equip ? "" : "disabled", t(equip_label),
            signed_in && unlocked ? "" : "col-buddy-disabled",
            signed_in && unlocked ? "" : "disabled", t("Apply to all")));
        set_text(document_, "col-tiles", tiles);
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
        set_text(document_, "col-tiles", tiles_rml);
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
        if (s.id == collection_preview_id_) {
            preview = &s;
            break;
        }
    }
    if (!preview) {
        for (const auto& s : weapon->skins) {
            if (s.id == equipped_id) {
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
    const bool is_equipped = preview->id == equipped_id;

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
            if (!s.swatch.empty()) {
                variants_rml += std::format(
                    "<button action='col-pick' field='{}' class='col-swatch-btn {}' style='background-color:{};'></button>",
                    markup(s.id), active ? "es-red-line" : "es-line", markup(s.swatch));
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
        "<button action='col-equip' field='{}' class='col-equip {}' {}>{}</button>",
        markup(preview->name),
        variants_rml.empty() ? "" : std::format("<div class='col-variants'>{}</div>", variants_rml),
        markup(preview->id), is_equipped ? "es-green-wash" : "es-primary",
        is_equipped ? "disabled" : "", t(is_equipped ? "Equipped" : "Equip"));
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
            if (s->id == equipped_id) {
                eq = true;
                if (!sel) {
                    shown = s;
                }
            }
        }
        std::string thumb;
        if (!shown->image_asset.empty() && ui_.has_asset(shown->image_asset.substr(1))) {
            thumb = std::format("<img class='col-tile-img' src='{}'/>", markup(shown->image_asset));
        } else {
            const std::string bar = !shown->swatch.empty()
                ? std::format("<div class='col-swatch-bar es-line' style='background-color:{};'></div>",
                              markup(shown->swatch))
                : std::format("<span class='es-muted'>{}</span>", t(weapon->label));
            thumb = "<div style='height:62px;display:flex;align-items:center;'>" + bar + "</div>";
        }
        std::string badge = eq
            ? std::format("<span class='col-tile-tag es-green'>{}</span>", t("Equipped"))
            : "";
        if (group.size() > 1) {
            badge += std::format("<span class='col-tile-count es-muted'>{} {}</span>",
                                 group.size(), t("variants"));
        }
        tiles_rml += std::format(
            "<button action='col-pick' field='{}' class='col-tile es-control {}'>"
            "{}<span class='col-tile-name es-text'>{}</span>{}</button>",
            markup(shown->id), sel ? "es-red-line es-red-wash" : "es-line",
            thumb, markup(group.front()->name), badge);
    }
    set_text(document_, "col-tiles", tiles_rml);
}

bool PlayerScreens::handle_collection_action(const std::string& action, Rml::Element* element)
{
    const std::string field = element->GetAttribute<Rml::String>("field", {});
    if (action == "col-buddy-weapon") {
        for (const auto* id : {"ghost", "sheriff", "vandal", "phantom", "guardian", "operator"}) {
            if (field == id) { collection_buddy_weapon_ = field; return true; }
        }
        return false;
    }
    if ((action == "col-buddy-equip" || action == "col-buddy-all") && collection_tab_ == "buddies" && workshop_session_) {
        if (av::workshop::equip_buddy(*workshop_session_, menus_.ui_prefs_.buddy_selections, collection_buddy_weapon_, collection_preview_id_, action == "col-buddy-all"))
            menus_.save_ui_prefs();
        return true;
    }
    if (action == "col-tab" && !field.empty()) {
        if (field == "agents" && menus_.return_to_ == Screen::pause) return true;
        collection_tab_ = field;
        collection_preview_id_.clear();
        return true;
    }
    if (action == "col-pick" && !field.empty()) {
        collection_preview_id_ = field;
        return true;
    }
    if (action == "col-equip" && !field.empty()) {
        if (menus_.return_to_ == Screen::pause &&
            (!menus_.try_practice_skin || !menus_.try_practice_skin(collection_tab_, field))) {
            menus_.error(t("Could not load skin in practice."));
            return true;
        }
        menus_.ui_prefs_.equip_skin(collection_tab_, field);
        menus_.save_ui_prefs();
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
    std::string cards;
    const auto& current = menus_.ui_prefs_.agent;
    for (size_t i = 0; i < catalog_.agents.size(); ++i) {
        const auto& agent = catalog_.agents[i];
        const bool is_on = agent.id == current;
        const bool is_focus = int(i) == agent_focus_;
        std::string kit_rml;
        for (const auto& item : agent.kit) {
            kit_rml += std::format(
                "<span class='ap-kit-pill es-bg es-line'>"
                "<span class='inline es-red-2' style='margin-right:4px;'>{}</span>{}</span>",
                markup(resolve_key_label(menus_.settings_.binds, item.action)),
                t(item.label));
        }
        const std::string face = ui_.has_asset(agent.face_asset.substr(1))
            ? std::format("<img class='ap-face es-bg es-line' src='{}'/>", markup(agent.face_asset))
            : "<div class='ap-face es-bg es-line'></div>";
        cards += std::format(
            "<button action='ap-pick' field='{}' index='{}' class='ap-card es-control {}'>"
            "{}<div class='ap-body'>"
            "<div class='ap-name-row'>"
            "<span class='ap-name es-text'><span class='ap-key es-bg es-line-2 es-soft'>{}</span>{}</span>"
            "{}"
            "</div>"
            "<span class='ap-role es-muted'>{}</span>"
            "<div class='ap-kit'>{}</div>"
            "</div></button>",
            markup(agent.id), i,
            is_on ? "es-red-wash es-red-line" : is_focus ? "es-red-line" : "es-line-2",
            face, i + 1, markup(agent.name),
            is_on ? std::format("<span class='es-primary' style='padding:2px 6px;font-size:10px;'>{}</span>",
                                t("Playing"))
                  : "",
            t(agent.role), kit_rml);
    }
    set_text(document_, "ap-list", cards);
}

bool PlayerScreens::handle_agent_action(const std::string& action, Rml::Element* element)
{
    if (action == "ap-pick") {
        const std::string field = element->GetAttribute<Rml::String>("field", {});
        if (!field.empty()) {
            const bool changed = menus_.ui_prefs_.agent != field;
            menus_.ui_prefs_.agent = field;
            menus_.save_ui_prefs();
            action_ = changed ? MenuAction::start : MenuAction::resume;
            return true;
        }
    }
    return false;
}

}
