#include "player_screens.hpp"

#include "chat_color.hpp"
#include "crosshair.hpp"
#include "../services/crosshair_code.hpp"
#include "crosshair_presets.hpp"
#include "sens_tools.hpp"
#include "player_data.hpp"
#include "valorant_import.hpp"
#include "valorant_preview.hpp"

#include <RmlUi/Core.h>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>

#include <algorithm>
#include <utility>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <format>
#include <stdexcept>
#include <tuple>

namespace aimval {
namespace {

// A small screen painted in the colors the theme sets.
std::string theme_preview(const Theme& theme, std::string_view name)
{
    return std::format(
        "<span class='theme-screen theme-preview-{}'>"
        "<span class='theme-bar'><span class='theme-accent'></span><span class='theme-muted'></span>"
        "<span class='theme-muted'></span></span>"
        "<span class='theme-block'><span class='theme-text' style='width:70%;'></span>"
        "<span class='theme-muted' style='width:45%;'></span><span class='theme-button theme-accent'></span></span>"
        "<span class='theme-name'>{}</span></span>",
        &theme - themes.data(), name);
}

constexpr int chat_tab = PlayerScreens::chat_settings_tab;
constexpr std::array settings_tabs{
    "General", "Crosshair", "Controls", "Video", "Audio", "Language", "Appearance", "Chat"
};
// Values index settings_tabs and preserve the existing tab IDs.
constexpr std::array settings_tab_order{0, 2, 1, 3, 4, chat_tab, 5, 6};
constexpr std::array chat_preset_labels{
    "Quick chat 1", "Quick chat 2", "Quick chat 3", "Quick chat 4", "Quick chat 5", "Quick chat 6"
};
constexpr std::array chat_word_fields{"chat-filter", "chat-watch"};
constexpr std::array<std::size_t, 2> chat_word_caps{100, 20};

const ChatOption* find_chat_option(std::string_view key)
{
    const auto option = std::ranges::find(chat_options, key, &ChatOption::key);
    return option == chat_options.end() ? nullptr : &*option;
}

constexpr auto keybind_actions = std::to_array<std::pair<const char*, const char*>>({
    {"moveForward", "Forward"}, {"moveBack", "Backward"}, {"moveLeft", "Left"},
    {"moveRight", "Right"}, {"jump", "Jump"}, {"walk", "Walk"}, {"crouch", "Crouch"},
    {"fire", "Fire"}, {"ads", "Aim down sights"}, {"adsZoom2", "Toggle Zoom Level"}, {"reload", "Reload"}, {"use", "Use"},
    {"equipPrimary", "Primary weapon"}, {"equipSecondary", "Secondary weapon"},
    {"equipMelee", "Melee"}, {"equipSpike", "Spike"}, {"equipLast", "Last equipped weapon"}, {"inspect", "Inspect"},
    {"ability1", "Ability 1"}, {"ability2", "Ability 2"}, {"ability3", "Ability 3"},
    {"ultimate", "Ultimate"}, {"bigMap", "Map"}, {"buyMenu", "Buy menu"},
    {"scoreboard", "Scoreboard"},
    {"agentPicker", "Change agent"}, {"serverAgentPicker", "Change server agent"},
    {"allChat", "Global chat"},
    {"quickChat1", chat_preset_labels[0]}, {"quickChat2", chat_preset_labels[1]},
    {"quickChat3", chat_preset_labels[2]}, {"quickChat4", chat_preset_labels[3]},
    {"quickChat5", chat_preset_labels[4]}, {"quickChat6", chat_preset_labels[5]},
    {"flagStuck", "Flag stuck spawn"}, {"flagSeen", "Flag seen at spawn"},
    {"flagAngle", "Flag unfair angle"}, {"flagOther", "Flag other"},
    {"skipVote", "Skip scene vote"}, {"restart", "Restart replay"},
    {"practiceSave", "Save practice position"}, {"practiceFind", "Find Incendiary lineup"},
});

constexpr std::array<const char*, 9> xh_colors{
    "White", "Green", "Yellow green", "Green yellow", "Yellow", "Cyan", "Pink", "Red", "Custom"
};
constexpr std::array<const char*, 8> xh_hex{
    "#ffffff", "#00ff00", "#7fff00", "#dfff00", "#ffff00", "#00ffff", "#ff00ff", "#ff0000"
};

std::string crosshair_preview(const nlohmann::json& profile, const av::CrosshairInput& input,
                              float zoom = 1.f, float limit = 0.f)
{
    const auto parts = av::crosshair_draw_rects(profile, input);
    if (limit > 0.f) {
        float radius = 1.f;
        for (const auto& part : parts) {
            for (const float edge : part.bounds) radius = std::max(radius, std::abs(edge));
        }
        zoom = std::min(zoom, limit / radius);
    }
    std::string out = "<div class='xh-center'>";
    for (const auto& r : parts) {
        out += std::format(
            "<div class='xh-rect {}' style='left:{:.2f}px;top:{:.2f}px;width:{:.2f}px;height:{:.2f}px;"
            "background-color:#{:02x}{:02x}{:02x}{:02x};'></div>",
            input.scope > 0 ? "xh-sniper-dot" : "", r.bounds[0] * zoom, r.bounds[1] * zoom,
            (r.bounds[2] - r.bounds[0]) * zoom, (r.bounds[3] - r.bounds[1]) * zoom,
            int(std::lround(r.color[0] * 255)), int(std::lround(r.color[1] * 255)),
            int(std::lround(r.color[2] * 255)), int(std::lround(r.color[3] * 255)));
    }
    return out + "</div>";
}

std::string fold_search(std::string text)
{
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

nlohmann::json& active_crosshair_node(nlohmann::json& root, std::string_view scope)
{
    if (scope == "ads") {
        if (!root.contains("ads") || !root["ads"].is_object()) {
            root["ads"] = nlohmann::json::object();
        }
        return root["ads"];
    }
    return root;
}

bool parse_double(std::string_view text, double& out)
{
    if (text.empty()) {
        return false;
    }
    char* end{};
    std::string copy(text);
    const double val = std::strtod(copy.c_str(), &end);
    if (end != copy.c_str() + copy.size() || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
}

bool valid_hex_color(std::string_view text)
{
    if (text.size() != 7 || text.front() != '#') {
        return false;
    }
    return std::ranges::all_of(text.substr(1), [](char ch) {
        const auto uch = static_cast<unsigned char>(ch);
        return std::isxdigit(uch) != 0;
    });
}

std::string tracer_value_label(const TracerRange& range, double value)
{
    if (range.value == &TracerLook::brightness) return std::format("{:.1f}x", value);
    if (range.value == &TracerLook::width) return std::format("{:.1f} cm", value * 100);
    if (range.value == &TracerLook::length) return std::format("{:.1f} m", value);
    if (range.value == &TracerLook::lifetime) return std::format("{:.0f} ms", value * 1000);
    return std::format("{:.0f}%", value * 100);
}

}

void PlayerScreens::layout_theme_cards()
{
    auto* grid = document_->GetElementById("theme-grid");
    if (!grid) return;
    const float width = grid->GetClientWidth();
    if (width <= 0 || width == grid->GetAttribute("layout-width", 0.f)) return;
    grid->SetAttribute("layout-width", width);

    constexpr float minimum = 230.f;
    constexpr float gap = 16.f;
    const int columns = std::clamp(int((width + gap) / (minimum + gap)), 1, grid->GetNumChildren());
    const float card_width = std::floor((width - (columns - 1) * gap) * 32.f / columns) / 32.f;
    const auto css_width = std::format("{:.3f}px", card_width);
    for (int i = 0; i < grid->GetNumChildren(); ++i) {
        grid->GetChild(i)->SetProperty("width", css_width);
    }
}

void PlayerScreens::update_settings()
{
    const bool in_match = menus_.match_settings();
    for (const char* id : {"nav-lobby", "nav-creator", "nav-online", "nav-collection"}) {
        if (auto* element = document_->GetElementById(id)) {
            if (in_match) {
                element->SetProperty("display", "none");
            } else {
                element->RemoveProperty("display");
            }
        }
    }
    const auto* capture_profile = _wgetenv(L"AIMVAL_PLAYER_SETTINGS");
    if (std::getenv("AIMVAL_LOCAL_CHAT_CAPTURE") && capture_profile &&
        menus_.path_ == std::filesystem::path(capture_profile)) {
        menus_.settings_tab_ = chat_tab;
    }
    const int active_tab = std::clamp(menus_.settings_tab_, 0, int(settings_tabs.size()) - 1);
    document_->SetClass("st-appearance", active_tab == 6);
    document_->SetClass("st-crosshair", active_tab == 1);
    auto* xh_fixed = document_->GetElementById("xh-fixed");
    auto* xh_dialog = document_->GetElementById("xh-pro-dialog");
    if (active_tab != 1) {
        xh_local_loaded_ = false;
        xh_dialog->SetClass("is-open", false);
    }
    const bool from_pause = in_match || menus_.return_to_ == Screen::pause;
    document_->SetClass("st-lab-page", true);
    if (from_pause) {
        document_->SetClass("lab-shell", true);
        document_->SetClass("st-pause-settings", true);
        if (auto* bar = document_->QuerySelector(".tb")) bar->SetClass("lab-context", true);
    }
    auto* scroll_body = document_->GetElementById("st-body");
    const bool tab_changed = active_tab != settings_scroll_tab_;
    if (tab_changed) {
        if (scroll_body) {
            settings_scroll_[settings_scroll_tab_] = scroll_body->GetScrollTop();
            pending_scroll_ = settings_scroll_[active_tab];
        }
        settings_scroll_tab_ = active_tab;
    }
    // Keep text typed into a numeric field when the page rebuilds or the category changes.
    if (!num_edit_field_.empty()) {
        if (auto* input = dynamic_cast<Rml::ElementFormControl*>(
                document_->GetElementById("active-num-input"))) {
            num_edit_text_ = input->GetValue();
        }
    }
    std::string chat_focus_id;
    std::string chat_focus_text;
    bool chat_focus_keyboard = false;
    if (auto* focus = dynamic_cast<Rml::ElementFormControl*>(ui_.context().GetFocusElement());
        active_tab == chat_tab && focus && focus->GetOwnerDocument() == document_ &&
        focus->IsClassSet("st-chat-input")) {
        chat_focus_id = focus->GetId();
        chat_focus_text = focus->GetValue();
        chat_focus_keyboard = focus->IsPseudoClassSet("focus-visible");
    }
    for (std::size_t i = 0; i < chat_word_fields.size(); ++i) {
        if (auto* input = dynamic_cast<Rml::ElementFormControl*>(
                document_->GetElementById(chat_word_fields[i]))) {
            chat_word_drafts_[i] = input->GetValue();
        }
    }
    std::string tabs_rml;
    const auto icon_cache = lobby_cache_dir();
    for (int row = 0; row < int(settings_tab_order.size()); ++row) {
        const int i = settings_tab_order[row];
        const bool on = i == active_tab;
        std::string icon = settings_tabs[i];
        for (auto& c : icon) c = char(std::tolower(static_cast<unsigned char>(c)));
        tabs_rml += std::format(
            "<button action='st-tab' index='{}' class='st-tab es-line {}'>"
            "<img class='st-tab-ic es-raised' src='/{}'/>"
            "<span class='st-tab-name {}'>{}</span>"
            "<span class='st-tab-num {}'>{:02}</span></button>",
            i, on ? "es-red-left es-red-wash" : "es-panel",
            ensure_tool_icon_png(icon_cache, "set-" + icon, on),
            on ? "es-text" : "es-muted", t(settings_tabs[i]), on ? "es-red" : "es-dim", row + 1);
    }
    // port: app/valorant-import-ui.js:160-165 @ e2f5531
    tabs_rml += std::format("<button action='vi-open' class='st-tab st-import es-quiet es-red-left'>"
                            "{}</button>", t("Import VALORANT settings"));
    if (has_import_backup(menus_.path_)) {
        tabs_rml += std::format("<button action='vi-revert' class='st-tab st-import es-quiet es-red-left'>"
                                "{}</button>", t("Undo last import"));
    }
    tabs_rml += std::format("<button action='ov-open' class='st-tab st-import es-quiet es-red-left'>"
                            "{}</button>", t("Import OpenVAIM settings"));
    tabs_rml += std::format("<button action='welcome-open' class='st-tab st-import es-quiet es-red-left'>"
                            "{}</button>", t("Welcome guide"));
    set_text_if_changed(*document_->GetElementById("st-tabs"), tabs_rml);

    const auto num_input = [](std::string_view id, std::string_view field, std::string_view classes,
                              std::string_view value) {
        return std::format("<input id='{}' type='text' field='{}' class='st-input es-input {}' value='{}'/>",
                           id, markup(field), classes, markup(value));
    };
    const auto num_row = [&](std::string_view id, std::string_view label, const std::string& display,
                             const std::string& edit_value, double step_down, double step_up) {
        const bool direct = id == "cap" || id == "background-cap";
        const auto input_id = std::format("fps-{}", id);
        std::string ctrl;
        if (!direct && num_edit_field_ == id) {
            ctrl = num_input("active-num-input", id, "", num_edit_text_.value_or(edit_value)) +
                std::format("<button action='num-cancel' class='es-control'>{}</button>", t("Cancel"));
        } else {
            const auto middle = direct ? num_input(input_id, id, "st-val", "") : std::format(
                "<button action='num-edit' field='{}' class='st-val es-control'>{}</button>",
                markup(id), markup(display));
            ctrl = std::format(
                "<button action='num-step' field='{}' step='{:.6g}' class='st-step es-control'>-</button>"
                "{}"
                "<button action='num-step' field='{}' step='{:.6g}' class='st-step es-control'>+</button>",
                markup(id), step_down, middle, markup(id), step_up);
        }
        const auto row_label = direct
            ? std::format("<label for='{}' class='st-row-label es-text'>{}</label>", input_id, t(label))
            : std::format("<span class='st-row-label es-text'>{}</span>", t(label));
        return std::format("<div class='st-row'>{}<div class='st-ctrl'>{}</div></div>", row_label, ctrl);
    };

    const auto toggle_row = [&](std::string_view action, std::string_view field,
                                std::string_view label, bool on) {
        const auto label_html = std::format("<span class='st-row-label es-text'>{}</span>", t(label));
        return std::format(
            "<div class='st-row'>{}"
            "<div class='st-ctrl'><button action='{}' field='{}' class='st-toggle es-control {}'>{}</button></div></div>",
            label_html, markup(action), markup(field), on ? "es-red-wash" : "",
            t(on ? "On" : "Off"));
    };

    const auto chat_row = [&](const ChatOption& option) {
        const auto value = menus_.settings_.chat.*option.value;
        const auto field = std::string("chat:") + option.key;
        if (option.toggle()) return toggle_row("chat-option", option.key, option.label, value != 0);
        if (!option.choices[0]) {
            const auto display = option.value == &ChatSettings::fold && value == 0
                ? t("Off") : chat_option_text(option, value);
            return num_row(field, option.label, display, std::to_string(value), -option.step, option.step);
        }

        std::string buttons;
        for (int i = option.low; i <= option.high; ++i) {
            buttons += std::format(
                "<button action='chat-option' field='{}' index='{}' class='es-control {}'>{}</button>",
                option.key, i, value == i ? "es-red-wash" : "", t(option.choices[i]));
        }
        return std::format(
            "<div class='st-row'><span class='st-row-label es-text'>{}</span>"
            "<div class='st-seg'>{}</div></div>", t(option.label), buttons);
    };

    std::string body;
    if (active_tab == 0) {
        const auto metrics = compute_sens_metrics(menus_.settings_.sensitivity, menus_.settings_.dpi);
        const auto* game = find_sens_game(sens_other_game_);
        const double converted = game ? convert_to_valorant_sens(sens_other_value_, game->yaw) : 0.0;

        body += "<div class='st-columns'><div class='st-col'>";
        body += std::format("<h2 class='st-section-title'>{}</h2>", t("Mouse"));
        body += num_row("sens", "Sensitivity",
                        std::format("{:.6g}", menus_.settings_.sensitivity),
                        std::format("{:.4f}", menus_.settings_.sensitivity), -0.02, 0.02);
        body += num_row("ads", "ADS multiplier",
                        std::format("{:.6g}", menus_.settings_.ads),
                        std::format("{:.3f}", menus_.settings_.ads), -0.05, 0.05);
        body += num_row("scope", "Scope multiplier",
                        std::format("{:.6g}", menus_.settings_.scope),
                        std::format("{:.3f}", menus_.settings_.scope), -0.05, 0.05);
        body += std::format(
            "<div class='st-row'>"
            "<span class='st-row-label es-text'>{}</span>"
            "<div class='st-seg'>"
            "<button action='sens-ads-mode' index='0' class='es-control {}'>{}</button>"
            "<button action='sens-ads-mode' index='1' class='es-control {}'>{}</button>"
            "</div></div>",
            t("Aim down sights"),
            !menus_.settings_.ads_toggle ? "es-red-wash" : "", t("Hold"),
            menus_.settings_.ads_toggle ? "es-red-wash" : "", t("Toggle"));
        const bool sniper_toggle = menus_.settings_.sniper_ads_toggle.value_or(menus_.settings_.ads_toggle);
        body += std::format(
            "<div class='st-row'><span class='st-row-label es-text'>{}</span>"
            "<div class='st-seg'><button action='sens-sniper-mode' index='0' class='es-control {}'>{}</button>"
            "<button action='sens-sniper-mode' index='1' class='es-control {}'>{}</button></div></div>",
            t("Sniper rifle aim"),
            !sniper_toggle ? "es-red-wash" : "", t("Hold"),
            sniper_toggle ? "es-red-wash" : "", t("Toggle"));
        if (sniper_toggle) {
            body += std::format(
                "<div class='st-row'><span class='st-row-label es-text'>{}</span>"
                "<div class='st-seg'><button action='sens-scope-zoom' index='0' class='es-control {}'>{}</button>"
                "<button action='sens-scope-zoom' index='1' class='es-control {}'>{}</button></div></div>",
                t("2x zoom (toggle scope)"),
                !menus_.settings_.scope_zoom_key_only ? "es-red-wash" : "", t("Second click"),
                menus_.settings_.scope_zoom_key_only ? "es-red-wash" : "", t("2x key only"));
            body += std::format(
                "<div class='st-row'><span class='st-row-label es-text'>{}</span>"
                "<div class='st-seg'><button action='sens-auto-rescope' index='1' class='es-control {}'>{}</button>"
                "<button action='sens-auto-rescope' index='0' class='es-control {}'>{}</button></div></div>",
                t("Auto Re-enter Scope"),
                menus_.settings_.auto_rescope_sniper ? "es-red-wash" : "", t("On"),
                !menus_.settings_.auto_rescope_sniper ? "es-red-wash" : "", t("Off"));
        }
        body += num_row("dpi", "Mouse DPI",
                        std::format("{}", menus_.settings_.dpi),
                        std::format("{}", menus_.settings_.dpi), -100, 100);
        body += std::format(
            "<div class='st-row'>"
            "<span class='st-row-label es-text'>{}</span>"
            "<span class='es-soft'>{:.1f} deg (16:9)</span></div>",
            t("Horizontal FOV"), fov_);
        body += std::format(
            "<div class='st-row'><span class='st-row-label es-text'>{}</span>"
            "<div class='st-seg'><button action='view-hand' index='1' class='es-control {}'>{}</button>"
            "<button action='view-hand' index='0' class='es-control {}'>{}</button></div></div>",
            t("Viewmodel Position"),
            menus_.settings_.left_handed ? "es-red-wash" : "", t("Left"),
            !menus_.settings_.left_handed ? "es-red-wash" : "", t("Right"));

        body += std::format(
            "<div class='st-row'>"
            "<span class='st-row-label es-text'>{}</span>"
            "<div class='st-seg'>"
            "<button action='sens-movement' index='1' class='es-control {}'>VALORANT</button>"
            "<button action='sens-movement' index='0' class='es-control {}'>Upstream</button>"
            "</div></div>",
            t("Movement rules"),
            menus_.settings_.movement_ruleset == "valorant" ? "es-red-wash" : "",
            menus_.settings_.movement_ruleset == "upstream" ? "es-red-wash" : "");
        body += toggle_row("share-ranked-replays", "", "Post top 10 replays publicly", menus_.settings_.share_ranked_replays);
        body += toggle_row("discord-presence", "", "Discord activity", menus_.settings_.discord_presence);
        body += std::format("<h2 class='st-section-title st-section-gap'>{}</h2>",
                            t("Training"));
        body += toggle_row("restart-death", "", "Restart when a bot kills you", menus_.ui_prefs_.auto_restart_on_death);
        body += toggle_row("skip-death", "", "Skip death animation",
                           menus_.settings_.skip_death_cam);
        body += toggle_row("restart-win", "", "Restart on clear or timeout", menus_.ui_prefs_.auto_restart_on_win);
        body += toggle_row("preaim-analysis", "", "Pre-aim analysis for new runs", menus_.settings_.preaim_analysis);

        body += "</div><div class='st-col'>";
        body += std::format("<h2 class='st-section-title'>{}</h2>", t("Sensitivity tools"));
        body += std::format(
            "<div class='sens-stats'>"
            "<div class='sens-stat es-panel es-line es-red-top'><span class='es-muted'>{}</span><strong>{}</strong></div>"
            "<div class='sens-stat es-panel es-line es-red-top'><span class='es-muted'>{}</span><strong>{}</strong></div>"
            "<div class='sens-stat es-panel es-line es-red-top'><span class='es-muted'>{}</span><strong>{}</strong></div>"
            "</div>",
            t("eDPI"), metrics.valid ? std::format("{:.1f}", metrics.edpi) : "-",
            t("cm / 360"), metrics.valid ? std::format("{:.1f}", metrics.cm_per_360) : "-",
            t("in / 360"), metrics.valid ? std::format("{:.2f}", metrics.inches_per_360) : "-");

        body += std::format("<h3 class='st-section-title'>{}</h3>", t("Convert from another game"));
        body += "<div class='st-row'><span class='st-row-label es-text'>" +
                t("Game") + "</span><div class='st-seg'>";
        for (const auto& entry : sens_games) {
            if (entry.id == "valorant") {
                continue;
            }
            body += std::format(
                "<button action='sens-game' field='{}' class='es-control {}'>{}</button>",
                entry.id, entry.id == sens_other_game_ ? "es-red-wash" : "", markup(entry.name));
        }
        body += "</div></div>";
        body += num_row("other-sens", "Sensitivity in that game",
                        std::format("{:.6g}", sens_other_value_),
                        std::format("{:.3f}", sens_other_value_), -0.1, 0.1);
        body += std::format(
            "<div class='st-row'>"
            "<span class='st-row-label es-text'>{}</span>"
            "<div class='st-ctrl'>"
            "<span class='es-text'>{}</span>"
            "<button action='sens-use-conv' class='es-primary'>{}</button>"
            "</div></div>",
            t("VALORANT equivalent"),
            converted > 0.0 ? std::format("{:.3f}", converted) : "-",
            t("Use in trainer"));

        body += std::format("<h3 class='st-section-title st-section-gap'>{}</h3>",
                            t("Your VALORANT sensitivity in other games"));
        for (const auto& entry : sens_games) {
            if (entry.id == "valorant") {
                continue;
            }
            const double val = convert_from_valorant_sens(menus_.settings_.sensitivity, entry.yaw);
            body += std::format(
                "<div class='sens-table-row es-panel es-line'>"
                "<strong class='es-text'>{}</strong><span class='es-soft'>{:.3f}</span></div>",
                markup(entry.name), val);
        }
        if (!sens_status_.empty()) {
            body += std::format("<div class='es-green' style='margin-top:8px;'>{}</div>",
                                markup(sens_status_));
        }
        body += "</div></div>";
    } else if (active_tab == 1) {
        auto& root = menus_.settings_.crosshair;
        const auto ads = root.find("ads");
        const auto defaults = nlohmann::json::object();
        const auto& cfg = xh_scope_ != "ads" ? root :
            ads != root.end() && ads->is_object() ? *ads : defaults;
        const bool is_sniper = xh_scope_ == "sniper";

        if (!xh_local_loaded_) {
            xh_local_profiles_ = read_local_crosshair_profiles(valorant_config_root());
            xh_local_loaded_ = true;
            xh_local_choice_ = -1;
        }
        const CrosshairBackground dark{"dark", "Dark", {}};
        if (xh_backgrounds_.empty()) {
            const auto add_map = [&](const std::string& id, const std::string& name) {
                const auto scene = "ui/menu/crosshair/maps/" + id + ".jpg";
                if (has_asset(scene)) {
                    xh_backgrounds_.push_back({id, name, scene, true});
                    return;
                }
                for (const auto& path : {"ui/menu/maps/" + id + "-large.jpg", "aim-maps/" + id + ".cover.webp"}) {
                    if (has_asset(path)) {
                        xh_backgrounds_.push_back({id, name, path});
                        break;
                    }
                }
            };
            add_map("range", "Range");
            for (const auto& id : menus_.maps_) {
                if (!id.empty() && id != "*" && id != "range") add_map(id, menus_.map_name(id));
            }
            xh_backgrounds_.insert(xh_backgrounds_.end(), {{"light", "Light", {}}, dark, {"mid", "Mid-gray", {}}});
        }
        const auto chosen = std::ranges::find(xh_backgrounds_, menus_.ui_prefs_.crosshair_background,
                                              &CrosshairBackground::id);
        const auto& background = chosen == xh_backgrounds_.end() ? dark : *chosen;
        const auto stage = [&](std::string_view stage_class, const CrosshairBackground& bg, std::string marks) {
            const char* color = bg.id == "light" ? "es-stage-lit" : bg.id == "mid" ? "es-stage-mid" : "es-stage";
            if (bg.first_person) {
                return std::format("<div class='xh-stage {} {}'><div class='xh-map-image' "
                                   "style='decorator:image(/{} fill);'></div>{}</div>",
                                   stage_class, color, bg.asset, marks);
            }
            const auto art = bg.asset.empty() ? "" : std::format(" style='decorator:image(/{} cover);'", bg.asset);
            return std::format("<div class='xh-stage {} {}'{}>{}</div>", stage_class, color, art, marks);
        };
        const auto map_switcher = [&](std::string_view id) {
            std::string out = std::format(
                "<div class='xh-maps'><button action='xh-bg-step' index='-1' class='es-control' aria-label='{}'>&lt;</button>"
                "<select id='{}' field='xh-background' class='es-control' aria-label='{}'>",
                t("Previous background"), id, t("Preview background"));
            for (const auto& bg : xh_backgrounds_) {
                out += std::format("<option value='{}' {}>{}</option>", markup(bg.id),
                    bg.id == background.id ? "selected" : "", markup(t(bg.name)));
            }
            return out + std::format("</select><button action='xh-bg-step' index='1' class='es-control' "
                                     "aria-label='{}'>&gt;</button></div>", t("Next background"));
        };

        std::string fixed = std::format("<label for='xh-local' class='st-section-title'>{}</label>",
                                        t("Saved VALORANT crosshairs"));
        const auto& profiles = xh_local_profiles_.profiles;
        if (profiles.empty()) {
            const auto status = xh_local_profiles_.status;
            const char* message = status == LocalCrosshairStatus::missing_config
                ? "VALORANT settings not found."
                : status == LocalCrosshairStatus::no_profiles ? "No saved crosshairs for the last-used account."
                : "Could not read the last-used account's crosshairs.";
            fixed += std::format("<div class='xh-empty es-muted'>{}</div>", t(message));
        } else {
            fixed += "<select id='xh-local' field='xh-local' class='es-control'>";
            auto applied = std::ranges::find(profiles, root, &ValorantProfile::crosshair);
            if (xh_local_choice_ >= 0 && std::size_t(xh_local_choice_) < profiles.size() &&
                profiles[xh_local_choice_].crosshair == root) {
                applied = profiles.begin() + xh_local_choice_;
            }
            if (applied == profiles.end()) {
                fixed += std::format("<option value='' selected disabled>{}</option>", t("Choose a crosshair"));
            }
            for (std::size_t i = 0; i < profiles.size(); ++i) {
                const auto& profile = profiles[i];
                const bool selected = profiles.begin() + i == applied;
                fixed += std::format(
                    "<option value='{}' {}><div class='xh-option-preview'>{}</div>"
                    "<span translate='no'>{}</span>{}</option>", i, selected ? "selected" : "",
                    crosshair_preview(profile.crosshair, {}, .75f, 11.f), markup(profile.name),
                    profile.active ? std::format("<span class='es-muted'> ({})</span>", t("Active in VALORANT")) : "");
            }
            fixed += "</select>";
        }

        av::CrosshairInput preview;
        preview.ads = xh_scope_ == "ads";
        preview.scope = is_sniper ? 1.0f : 0.0f;
        preview.movement_error_px = xh_err_preview_ ? 8.0f : 0.0f;
        preview.firing_error_px = xh_err_preview_ ? 10.0f : 0.0f;
        preview.fade = xh_err_preview_ ? .5f : 0.f;
        const std::string scope_lines = is_sniper ? "<div class='xh-scope-v'></div><div class='xh-scope-h'></div>" : "";
        // The scope shader uses the geometry's dot color and sizes the disc separately.
        float dot_scale = 1.f;
        if (is_sniper) {
            const float thickness = root.value("advancedOptions", false)
                ? std::clamp(root.value("sniperDotThickness", 1.f), 0.f, 4.f) : 1.f;
            dot_scale = thickness * 720.f * (12.f / 1080.f);
        }
        fixed += stage("xh-live", background, scope_lines + crosshair_preview(root, preview, dot_scale));
        fixed += map_switcher("xh-map");
        fixed += std::format(
            "<div class='xh-toolbar'>"
            "<button action='xh-err' class='es-control {}' aria-pressed='{}'>{}</button>"
            "<button id='xh-pro' action='xh-pro' class='es-control'>{}</button>"
            "<button action='xh-undo' class='es-control' {}>{}</button></div>",
            xh_err_preview_ ? "es-red-wash" : "", xh_err_preview_ ? "true" : "false", t("Error preview"),
            t("Pro crosshairs"), xh_undo_ ? "" : "disabled", t("Undo"));
        const auto code_hint = markup(t("Paste a crosshair code"));
        fixed += std::format(
            "<div class='xh-toolbar xh-code-toolbar'><div class='xh-code-entry'>"
            "<input id='xh-code' field='xh-code' type='text' maxlength='2048' "
            "class='es-control' aria-label='{}' value='{}'/>"
            "<span class='xh-code-hint es-muted' aria-hidden='true'>{}</span></div>"
            "<div class='xh-toolbar'><button action='xh-import-code' class='es-control'>{}</button>"
            "<button action='xh-copy-code' class='es-control'>{}</button></div></div>"
            "<div class='es-muted' aria-live='polite'>{}</div>",
            code_hint, markup(xh_code_), code_hint, t("Import code"), t("Copy code"), t(xh_status_));
        set_text_if_changed(*xh_fixed, fixed);

        const bool pro_was_open = xh_dialog->IsClassSet("is-open");
        xh_dialog->SetClass("is-open", xh_pro_open_);
        if (xh_pro_open_) {
            set_text(document_, "xh-pro-title", t("Pro crosshairs"));
            set_text(document_, "xh-pro-close", t("Close"));
            auto* search = document_->GetElementById("xh-search");
            search->SetAttribute("aria-label", t("Search crosshairs"));
            search->SetAttribute("placeholder", t("Search crosshairs"));
            if (!pro_was_open) {
                static_cast<Rml::ElementFormControl*>(search)->SetValue(xh_search_);
                search->Focus();
            }
            set_text_if_changed(*document_->GetElementById("xh-pro-maps"), map_switcher("xh-pro-map"));
            set_text(document_, "xh-pro-status", t(xh_pro_status_));
            const auto query = fold_search(xh_search_);
            const auto current_code = encode_crosshair_code(root);
            std::string cards;
            for (const bool popular : {true, false}) {
                std::string group;
                for (std::size_t i = 0; i < std::size(crosshair_presets); ++i) {
                    const auto& preset = crosshair_presets[i];
                    const bool is_popular = preset.tag.empty() || preset.tag == "Free agent";
                    const auto name_and_tag = fold_search(std::format("{} {}", preset.name, preset.tag));
                    if (popular != is_popular || name_and_tag.find(query) == std::string::npos) {
                        continue;
                    }
                    const auto config = decode_crosshair_code(preset.code);
                    if (!config) continue;
                    const bool active = encode_crosshair_code(*config) == current_code;
                    group += std::format(
                        "<div class='xh-pro-card'><div class='xh-pro-name'><strong translate='no'>{}</strong><span class='es-muted'>{}</span>"
                        "</div><div class='xh-pro-views'>{}{}</div><div class='xh-toolbar'>"
                        "<button action='xh-preset' index='{}' class='es-control {}' {}>{}</button>"
                        "<button action='xh-preset-copy' index='{}' class='es-control'>{}</button></div></div>",
                        markup(preset.name), preset.tag.empty() ? t("Community") : markup(preset.tag),
                        stage("xh-pro-reticle", dark, crosshair_preview(*config, {})),
                        stage("xh-pro-scene", background, crosshair_preview(*config, {})),
                        i, active ? "es-red-wash" : "", active ? "disabled" : "",
                        t(active ? "In use" : "Use"), i, t("Copy code"));
                }
                if (!group.empty()) cards += std::format("<h3 class='st-section-title'>{}</h3><div class='xh-pro-grid'>{}</div>",
                                                         t(popular ? "Popular" : "Pros"), group);
            }
            if (cards.empty()) cards = "<p class='es-muted'>" + t("No matching crosshairs.") + "</p>";
            set_text_if_changed(*document_->GetElementById("xh-pro-list"), cards);
        }
        body += "<div class='xh-toolbar xh-groups'>";
        for (const auto& [id, label] : {std::pair{"primary", "Primary"}, {"ads", "ADS"},
                                      {"sniper", "Sniper"}, {"general", "General"}}) {
            body += std::format("<button action='xh-scope' field='{}' class='es-control {}' aria-pressed='{}'>{}</button>",
                                id, xh_scope_ == id ? "es-red-wash" : "",
                                xh_scope_ == id ? "true" : "false", t(label));
        }
        body += "</div>";
        if (xh_scope_ == "general") {
            body += toggle_row("xh-root-toggle", "advancedOptions", "Use advanced options",
                               root.value("advancedOptions", false));
            body += toggle_row("xh-root-toggle", "adsUsePrimary", "Copy primary crosshair for ADS",
                               root.value("adsUsePrimary", true));
            body += toggle_row("xh-root-toggle", "primaryOnShotguns", "Use primary crosshair on shotguns",
                               root.value("primaryOnShotguns", false));
            body += toggle_row("xh-root-toggle", "fadeWithFiringError", "Fade crosshair with firing error",
                               root.value("fadeWithFiringError", true));
            body += toggle_row("xh-root-toggle", "showSpectatedCrosshair", "Show spectated crosshair",
                               root.value("showSpectatedCrosshair", true));
        } else if (is_sniper) {
            if (!root.value("advancedOptions", false)) {
                body += "<p class='es-muted'>" + t("Turn on Advanced options to preview your sniper settings.") + "</p>";
            }
            body += toggle_row("xh-root-toggle", "sniperCenterDot", "Center dot",
                               root.value("sniperCenterDot", true));
            const int s_color = std::clamp(root.value("sniperColorIndex", 7), 0, 8);
            body += "<div class='st-row'><span class='st-row-label es-text'>" +
                    t("Color") + "</span><div class='st-seg'>";
            for (int i = 0; i < int(xh_colors.size()); ++i) {
                body += std::format(
                    "<button action='xh-sniper-color' index='{}' class='es-control {}'>{}</button>",
                    i, i == s_color ? "es-red-wash" : "", t(xh_colors[i]));
            }
            body += "</div></div>";
            if (s_color == 8) {
                body += std::format(
                    "<div class='st-row'><span class='st-row-label es-text'>{}</span>"
                    "<div class='st-ctrl'><input type='text' field='xh:sniperColor' class='st-input es-input' value='{}'/></div></div>",
                    t("Custom hex"), markup(root.value("sniperColor", std::string("#ffffff"))));
            }
            body += num_row("xh:sniperDotThickness", "Center dot thickness",
                            std::format("{:.1f}", root.value("sniperDotThickness", 1.0)),
                            std::format("{:.1f}", root.value("sniperDotThickness", 1.0)), -0.5, 0.5);
            body += num_row("xh:sniperDotOpacity", "Center dot opacity",
                            std::format("{:.2f}", root.value("sniperDotOpacity", 0.75)),
                            std::format("{:.2f}", root.value("sniperDotOpacity", 0.75)), -0.05, 0.05);
        } else {
            const bool editing_ads = xh_scope_ == "ads";
            if (editing_ads && (!root.value("advancedOptions", false) || root.value("adsUsePrimary", true))) {
                body += std::format(
                    "<div class='st-row es-amber'><span>{}</span></div>",
                    t("Turn on Advanced options and turn off Copy primary crosshair to preview your ADS settings."));
            }
            const int color_idx = std::clamp(cfg.value("colorIndex", 0), 0, 8);
            body += "<div class='st-row'><span class='st-row-label es-text'>" +
                    t("Crosshair color") + "</span><div class='st-seg'>";
            for (int i = 0; i < int(xh_colors.size()); ++i) {
                std::string swatch;
                if (i < 8) {
                    swatch = std::format("<span class='inline' style='width:10px;height:10px;background-color:{};margin-right:5px;'></span>",
                                         xh_hex[i]);
                }
                body += std::format(
                    "<button action='xh-color' index='{}' class='es-control {}'>{}{}</button>",
                    i, i == color_idx ? "es-red-wash" : "", swatch, t(xh_colors[i]));
            }
            body += "</div></div>";
            if (color_idx == 8) {
                body += std::format(
                    "<div class='st-row'><span class='st-row-label es-text'>{}</span>"
                    "<div class='st-ctrl'><input type='text' field='xh:color' class='st-input es-input' value='{}'/></div></div>",
                    t("Custom hex"), markup(cfg.value("color", std::string("#ffffff"))));
            }
            body += toggle_row("xh-toggle", "outlines", "Outlines", cfg.value("outlines", true));
            body += num_row("xh:outlineThickness", "Outline thickness",
                            std::format("{:.0f}", cfg.value("outlineThickness", 1.0)),
                            std::format("{:.0f}", cfg.value("outlineThickness", 1.0)), -1, 1);
            body += num_row("xh:outlineOpacity", "Outline opacity",
                            std::format("{:.2f}", cfg.value("outlineOpacity", 0.5)),
                            std::format("{:.2f}", cfg.value("outlineOpacity", 0.5)), -0.1, 0.1);
            body += toggle_row("xh-toggle", "centerDot", "Center dot", cfg.value("centerDot", false));
            body += num_row("xh:centerDotThickness", "Center dot thickness",
                            std::format("{:.0f}", cfg.value("centerDotThickness", 2.0)),
                            std::format("{:.0f}", cfg.value("centerDotThickness", 2.0)), -1, 1);
            body += num_row("xh:centerDotOpacity", "Center dot opacity",
                            std::format("{:.2f}", cfg.value("centerDotOpacity", 1.0)),
                            std::format("{:.2f}", cfg.value("centerDotOpacity", 1.0)), -0.1, 0.1);
            body += toggle_row("xh-toggle", "overrideErrorOffset", "Override firing error offset",
                               cfg.value("overrideErrorOffset", false));

            const auto line_section = [&](const char* prefix, const char* title, double def_len,
                                          double def_op, double def_gap, bool def_move) {
                const std::string p(prefix);
                std::string out = std::format("<h3 class='st-section-title'>{}</h3>", t(title));
                out += toggle_row("xh-toggle", p + "Lines", "Show lines", cfg.value(p + "Lines", true));
                out += num_row("xh:" + p + "Opacity", "Opacity",
                               std::format("{:.2f}", cfg.value(p + "Opacity", def_op)),
                               std::format("{:.2f}", cfg.value(p + "Opacity", def_op)), -0.1, 0.1);
                out += num_row("xh:" + p + "Length", "Line length",
                               std::format("{:.0f}", cfg.value(p + "Length", def_len)),
                               std::format("{:.0f}", cfg.value(p + "Length", def_len)), -1, 1);
                out += toggle_row("xh-toggle", p + "VerticalSeparate", "Independent vertical length",
                                  cfg.value(p + "VerticalSeparate", false));
                if (cfg.value(p + "VerticalSeparate", false)) {
                    out += num_row("xh:" + p + "VerticalLength", "Vertical length",
                                   std::format("{:.0f}", cfg.value(p + "VerticalLength", def_len)),
                                   std::format("{:.0f}", cfg.value(p + "VerticalLength", def_len)), -1, 1);
                }
                out += num_row("xh:" + p + "Thickness", "Line thickness",
                               std::format("{:.0f}", cfg.value(p + "Thickness", 2.0)),
                               std::format("{:.0f}", cfg.value(p + "Thickness", 2.0)), -1, 1);
                out += num_row("xh:" + p + "Offset", "Line offset",
                               std::format("{:.0f}", cfg.value(p + "Offset", def_gap)),
                               std::format("{:.0f}", cfg.value(p + "Offset", def_gap)), -1, 1);
                out += toggle_row("xh-toggle", p + "MovementError", "Movement error",
                                  cfg.value(p + "MovementError", def_move));
                out += num_row("xh:" + p + "MovementErrorScale", "Movement error multiplier",
                               std::format("{:.2f}", cfg.value(p + "MovementErrorScale", 1.0)),
                               std::format("{:.2f}", cfg.value(p + "MovementErrorScale", 1.0)), -0.25, 0.25);
                out += toggle_row("xh-toggle", p + "FiringError", "Firing error",
                                  cfg.value(p + "FiringError", true));
                out += num_row("xh:" + p + "FiringErrorScale", "Firing error multiplier",
                               std::format("{:.2f}", cfg.value(p + "FiringErrorScale", 1.0)),
                               std::format("{:.2f}", cfg.value(p + "FiringErrorScale", 1.0)), -0.25, 0.25);
                return out;
            };
            body += line_section("inner", "Inner lines", 6.0, 0.8, 3.0, false);
            body += line_section("outer", "Outer lines", 2.0, 0.35, 10.0, true);
        }
    } else if (active_tab == 2) {
        body += std::format("<div class='st-columns st-media-columns'><div class='st-col'><h2 class='st-section-title'>{}</h2>",
                            t("Controls"));
        body += toggle_row("ctl-invert-y", "", "Invert mouse Y", menus_.settings_.invert_mouse_y);
        body += toggle_row("ctl-default-walk", "", "Default movement: walk",
                           menus_.settings_.default_to_walk);
        body += std::format(
            "<div class='st-row'>"
            "<span class='st-row-label es-text'>{}</span>"
            "<div class='st-seg'>"
            "<button action='sens-crouch-mode' index='0' class='es-control {}'>{}</button>"
            "<button action='sens-crouch-mode' index='1' class='es-control {}'>{}</button>"
            "</div></div>",
            t("Crouch mode"),
            !menus_.settings_.crouch_toggle ? "es-red-wash" : "", t("Hold"),
            menus_.settings_.crouch_toggle ? "es-red-wash" : "", t("Toggle"));
        {
            std::string buttons;
            constexpr std::array scroll_modes{"Off", "Up", "Down", "Both"};
            for (int i = 0; i < static_cast<int>(scroll_modes.size()); ++i) {
                buttons += std::format(
                    "<button action='scroll-jump' index='{}' class='es-control {}'>{}</button>", i,
                    menus_.settings_.scroll_jump == i ? "es-red-wash" : "", t(scroll_modes[i]));
            }
            body += std::format(
                "<div class='st-row'>"
                "<span class='st-row-label es-text'>{}</span>"
                "<div class='st-seg'>{}</div></div>",
                t("Scroll jump"), buttons);
        }
        body += std::format(
            "<div class='st-row'>"
            "<span class='st-row-label es-text'>{}</span>"
            "<div class='st-seg'>"
            "<button action='scroll-cycle' index='1' class='es-control {}'>{}</button>"
            "<button action='scroll-cycle' index='0' class='es-control {}'>{}</button>"
            "</div></div>",
            t("Scroll weapon cycle"),
            menus_.settings_.scroll_cycle ? "es-red-wash" : "", t("On"),
            !menus_.settings_.scroll_cycle ? "es-red-wash" : "", t("Off"));
        for (const auto& [action, label, enabled, on, off] : {
                 std::tuple{"auto-equip-strongest", "Auto-equip prioritizes", menus_.settings_.auto_equip_strongest, "Strongest", "Most recently equipped"},
                 std::tuple{"auto-equip-skip-melee", "Don't auto-equip melee", menus_.settings_.auto_equip_skip_melee, "On", "Off"}}) {
            body += std::format(
                "<div class='st-row'><span class='st-row-label es-text'>{}</span><div class='st-seg'>"
                "<button action='{}' index='1' class='es-control {}'>{}</button>"
                "<button action='{}' index='0' class='es-control {}'>{}</button></div></div>",
                t(label), action, enabled ? "es-red-wash" : "", t(on),
                action, !enabled ? "es-red-wash" : "", t(off));
        }
        body += std::format(
            "<h3 class='st-section-title'>{}</h3>"
            "<div class='st-row'><span class='es-muted'>{}</span></div>",
            t("Key bindings"), t("Esc cancels. Delete clears the binding."));
        // The left column also holds the seven rows above, so it takes fewer bindings.
        std::size_t left = keybind_actions.size() / 2 - 4;
        for (const auto& [action_id, label] : keybind_actions) {
            if (left-- == 0)
                body += std::format("</div><div class='st-col'><h2 class='st-section-title'>{}</h2>",
                                    t("More key bindings"));
            const auto it = menus_.settings_.binds.find(action_id);
            const nlohmann::json keys = it != menus_.settings_.binds.end()
                ? *it : nlohmann::json::array({0, 0});
            std::string slots;
            for (unsigned slot = 0; slot < 2; ++slot) {
                const unsigned vk = slot < keys.size() && keys[slot].is_number_integer()
                    ? keys[slot].get<unsigned>() : 0;
                const bool active = menus_.binding_ == action_id && menus_.bind_slot_ == slot;
                const std::string key_label = active ? tr("Press a key") : format_keybind_code(vk);
                slots += std::format(
                    "<button action='kb-bind' field='{}' index='{}' class='kb-btn es-control {}'>{}</button>",
                    action_id, slot, active ? "es-red-wash" : "", markup(key_label));
            }
            body += std::format(
                "<div class='st-row'>"
                "<span class='st-row-label es-text'>{}</span>"
                "<div class='kb-slots'>{}</div></div>",
                t(label), slots);
        }
        body += "</div></div>";
    } else if (active_tab == 3) {
        body += "<div class='st-columns st-media-columns'><div class='st-col'>";
        body += std::format("<h2 class='st-section-title'>{}</h2>", t("Video"));
        const auto video_label = [&](const char* label, const char* hint = nullptr) {
            if (!hint) {
                return std::format("<span class='st-row-label es-text'>{}</span>", t(label));
            }
            std::string out = std::format(
                "<div class='st-row-text'><span class='st-row-label es-text'>{}</span>", t(label));
            out += std::format("<span class='st-row-sub es-muted'>{}</span>", t(hint));
            out += "</div>";
            return out;
        };

        // port: app/video-settings.js:8-48 and app/site/next/js/BiMsX6Xn.js:19 @ 91eb5be
        body += "<div class='st-row'>" + video_label("Graphics profile") +
                "<div class='st-seg'><button action='vid-competitive-low' class='es-control'>" +
                t("Apply VALORANT Competitive Low") + "</button></div></div>";
        if constexpr (legacy_video_controls_enabled) {
        const auto active_preset = effective_graphics_preset(menus_.settings_);
        body += "<div class='st-row'>" +
                video_label("Graphics preset",
                            "Compatibility trades shadows and smoothing for speed") +
                "<div class='st-seg'>";
        constexpr std::array<std::pair<GraphicsPreset, const char*>, 4> preset_items{{
            {GraphicsPreset::compat, "Compatibility"},
            {GraphicsPreset::performance, "Performance"},
            {GraphicsPreset::balanced, "Balanced"},
            {GraphicsPreset::quality, "Quality"},
        }};
        for (size_t i = 0; i < preset_items.size(); ++i) {
            const auto [preset_id, preset_label] = preset_items[i];
            body += std::format(
                "<button action='vid-preset' index='{}' class='es-control {}'>{}</button>",
                i, active_preset == preset_id ? "es-red-wash" : "", t(preset_label));
        }
        body += "</div></div>";

        }
        // port: app/interface-mode.js:11-56 and app/video-settings.js:23 @ 91eb5be
        body += std::format(
            "<div class='st-row'>{}<div class='st-seg'>"
            "<button action='vid-interface' index='0' class='es-control {}'>{}</button>"
            "<button action='vid-interface' index='1' class='es-control {}'>{}</button>"
            "</div></div>",
            video_label("Interface"),
            menus_.settings_.interface_mode == InterfaceMode::enhanced ? "es-red-wash" : "",
            t("Enhanced"),
            menus_.settings_.interface_mode == InterfaceMode::performance ? "es-red-wash" : "",
            t("Performance"));

        body += std::format(
            "<div class='st-row'>{}<div class='st-seg'>"
            "<button action='vid-display' index='2' class='es-control {}'>{}</button>"
            "<button action='vid-display' index='0' class='es-control {}'>{}</button>"
            "<button action='vid-display' index='1' class='es-control {}'>{}</button>"
            "</div></div>",
            video_label("Display mode"),
            menus_.settings_.fullscreen ? "es-red-wash" : "", t("Fullscreen"),
            menus_.settings_.borderless && !menus_.settings_.fullscreen ? "es-red-wash" : "",
            t("Borderless"),
            !menus_.settings_.borderless ? "es-red-wash" : "", t("Windowed"));

        const auto video_choices = [&](const char* label, const char* action, int selected,
                                       const auto& choices, const auto& values) {
            body += "<div class='st-row'>" + video_label(label) +
                    "<div class='st-seg'>";
            for (size_t i = 0; i < choices.size(); ++i) {
                body += std::format(
                    "<button action='{}' index='{}' class='es-control {}'>{}</button>",
                    action, values[i], selected == values[i] ? "es-red-wash" : "", t(choices[i]));
            }
            body += "</div></div>";
        };
        video_choices("Anti-Aliasing", "vid-aa", menus_.settings_.anti_aliasing,
                      std::array{"None", "FXAA", "MSAA 2x", "MSAA 4x"}, std::array{0, 1, 2, 3});
#ifdef AIMVAL_FRAME_WARP
        if (reflex_available_)
            body += toggle_row("vid-frame-warp", "", "NVIDIA Reflex Frame Warp", menus_.settings_.frame_warp);
#endif
        // openVaim 1.5.0 3d-render-scale-v1, Dc2Dm9E6.js:2. The labels are the
        // options' "Render N%" values; the hint carries the current render size.
        int render_scale_index = 2;
        for (std::size_t i = 0; i < render_scale_options.size(); ++i) {
            if (valid_render_scale(menus_.settings_.render_scale) &&
                render_scale_options[i] == menus_.settings_.render_scale) {
                render_scale_index = static_cast<int>(i);
            }
        }
        video_choices("3D render scale", "vid-render-scale", render_scale_index,
                      std::array{"50%", "75%", "100%", "125%"}, std::array{0, 1, 2, 3});
        RECT client{};
        GetClientRect(static_cast<HWND>(menus_.window_), &client);
        const unsigned client_width = client.right > 0 ? static_cast<unsigned>(client.right) : 0;
        const unsigned client_height = client.bottom > 0 ? static_cast<unsigned>(client.bottom) : 0;
        const auto scale_layout = render_scale_layout(client_width, client_height,
                                                      menus_.settings_.render_scale);
        body += std::format(
            "<div class='st-row-note es-text'>{}</div>",
            t(client_width ? render_scale_hint(scale_layout.scene_width, scale_layout.scene_height)
                           : render_scale_hint(0, 0)));
        // openVaim Video Aspect ratio method, Screen scaling and Resolution (BiMsX6Xn.js EO,
        // vO, gO): black bars or stretch around the in-round game frame.
        const auto& aspect = menus_.settings_.aspect_method;
        video_choices("Aspect ratio method", "vid-aspect",
                      aspect == "letterbox" ? 1 : aspect == "valorant" ? 2 : 0,
                      std::array{"Fill", "Black bars", "VALORANT stretch"}, std::array{0, 1, 2});
        video_choices("Screen scaling", "vid-scaling",
                      menus_.settings_.screen_scaling == "fit" ? 1 : 0,
                      std::array{"Stretch to fill", "Keep ratio"}, std::array{0, 1});
        int resolution_index = 0;
        for (std::size_t i = 0; i < resolution_options.size(); ++i) {
            if (menus_.settings_.resolution_width == resolution_options[i][0] &&
                menus_.settings_.resolution_height == resolution_options[i][1]) {
                resolution_index = static_cast<int>(i) + 1;
            }
        }
        video_choices("Resolution", "vid-resolution", resolution_index,
                      std::array{"Native", "1920x1080", "1680x1050", "1440x1080", "1280x960",
                                 "1280x1024"},
                      std::array{0, 1, 2, 3, 4, 5});
        // openVaim 1.5.0 potato-split-v1 (app/video-settings.js:24-43, 123-145).
        if constexpr (legacy_video_controls_enabled) {
        video_choices("Map lamps", "vid-lamps", menus_.settings_.few_map_lamps ? 1 : 0,
                      std::array{"All", "2 nearest"}, std::array{0, 1});
        video_choices("Map textures", "vid-map-textures",
                      menus_.settings_.flat_map_textures ? 1 : 0,
                      std::array{"Normal", "Flat"}, std::array{0, 1});
        body += toggle_row("vid-sun-shadows", "", "Sun shadows", menus_.settings_.sun_shadows);
        }
        body += toggle_row("vid-vsync", "", "VSync", menus_.settings_.vsync);
        if constexpr (legacy_video_controls_enabled)
            body += toggle_row("vid-map-culling", "", "Map culling", menus_.settings_.map_culling);
        if constexpr (legacy_video_controls_enabled)
            body += toggle_row("vid-profile-passes", "", "Pass timings", menus_.settings_.profile_passes);
        body += toggle_row("vid-bot-ragdoll", "", "Bot ragdoll", menus_.settings_.bot_ragdoll);
        video_choices("Anisotropic Filtering", "vid-af", menus_.settings_.anisotropic_filtering,
                      std::array{"Off", "2x", "4x", "8x", "16x"}, std::array{1, 2, 4, 8, 16});
        if constexpr (legacy_video_controls_enabled) {
        body += toggle_row("vid-shadow-cascades", "", "Cascaded sun shadows",
                           menus_.settings_.shadow_cascades);
        body += toggle_row("vid-ssao", "", "Ambient occlusion", menus_.settings_.ssao);
        body += toggle_row("vid-map-vfx", "", "Map effects", menus_.settings_.map_vfx);
        body += std::format(
            "<div class='st-row'><label for='vid-map-vfx-density' "
            "class='st-row-label es-text'>{}</label><div class='st-ctrl'>"
            "<input id='vid-map-vfx-density' field='vid-map-vfx-density' type='range' "
            "class='st-map-density' min='0' max='1' step='0.01' value='{}'/></div></div>",
            t("Map effect density"), menus_.settings_.map_vfx_density);
        video_choices("Agent shadows", "vid-agent-shadows", menus_.settings_.agent_shadows,
                      std::array{"Off", "Blob"}, std::array{0, 1});

        }
        const int monitor_count = std::max(1, GetSystemMetrics(SM_CMONITORS));
        body += "<div class='st-row'>" +
                video_label("Monitor") +
                "<div class='st-seg'>";
        for (int m = 1; m <= monitor_count; ++m) {
            body += std::format(
                "<button action='vid-monitor' index='{}' class='es-control {}'>{}</button>",
                m, menus_.settings_.monitor == m ? "es-red-wash" : "", m);
        }
        body += "</div></div>";

        body += toggle_row("vid-background-limit", "", "Limit FPS in background",
                           menus_.settings_.limit_fps_background);
        body += num_row("background-cap", "Max FPS in background", "", "", -1, 1);
        body += num_row("cap", "FPS cap (0 for unlimited)", "", "", -60, 60);
        body += "<div class='st-row'>" +
                video_label("FPS presets") +
                "<div class='st-seg' id='fps-presets'>";
        for (int preset : {0, 144, 240, 360, 480}) {
            body += std::format(
                "<button action='vid-cap' index='{}' class='es-control'>{}</button>",
                preset,
                preset == 0 ? t("Unlimited") : std::to_string(preset));
        }
        body += "</div></div>";

        // openVaim 1.5.0 Performance counter (app/video-settings.js:83-86,
        // app/frame-meter.js:29-36 at 91eb5be).
        video_choices("Performance counter", "vid-performance-counter",
                      std::clamp(menus_.settings_.performance_counter, 0, 2),
                      std::array{"Off", "On", "On + details"}, std::array{0, 1, 2});

        body += "</div><div class='st-col'><h2 class='st-section-title'>" +
                t("Rendering and HUD") + "</h2>";
        body += "<div class='st-row'><span class='st-row-label es-text'>" +
                t("Enemy highlight color") + "</span><div class='st-seg'>";
        const std::array<const char*, 4> highlight_labels{
            "Red (Default)", "Purple (Tritanopia)", "Yellow (Deuteranopia)", "Yellow (Protanopia)"};
        for (int h = 0; h < 4; ++h) {
            body += std::format(
                "<button action='vid-highlight' index='{}' class='es-control {}'>{}</button>",
                h, menus_.settings_.enemy_highlight == h ? "es-red-wash" : "", t(highlight_labels[h]));
        }
        body += "</div></div>";

        if (reflex_available_) {
            body += "<div class='st-row'>" +
                    video_label("NVIDIA Reflex") +
                    "<div class='st-seg'>";
            const std::array<const char*, 3> reflex_labels{"Off", "On", "On + boost"};
            for (int r = 0; r < 3; ++r) {
                body += std::format(
                    "<button action='vid-reflex' index='{}' class='es-control {}'>{}</button>",
                    r, menus_.settings_.reflex == r ? "es-red-wash" : "", t(reflex_labels[r]));
            }
            body += "</div></div>";
        } else if (amd_anti_lag_available_) {
            body += "<div class='st-row'>" + video_label("AMD Radeon Anti-Lag 2") +
                    "<div class='st-seg'>";
            const int selected = menus_.settings_.reflex == 0 ? 0 : 1;
            const std::array<const char*, 2> labels{"Off", "On"};
            for (int r = 0; r < 2; ++r) {
                body += std::format(
                    "<button action='vid-reflex' index='{}' class='es-control {}'>{}</button>",
                    r, selected == r ? "es-red-wash" : "", t(labels[r]));
            }
            body += "</div></div>";
        } else {
            body += "<div class='st-row'>" + video_label("Low latency", "Supported NVIDIA or AMD GPU/driver required") +
                    "<div class='st-seg'><button class='es-control es-red-wash' disabled>" +
                    t("Off") + "</button></div></div>";
        }

        body += toggle_row("minimap-rotate", "", "Minimap rotate", menus_.settings_.minimap_rotates);
        body += std::format(
            "<div class='st-row'><label for='minimap-zoom' class='st-row-label es-text'>{}</label>"
            "<div class='st-ctrl'><span class='st-tracer-value es-muted' id='minimap-zoom-value'>{:.2f}</span>"
            "<input id='minimap-zoom' field='minimap-zoom' type='range' "
            "class='st-map-density' min='0.5' max='2' step='0.01' value='{}'/></div></div>",
            t("Minimap zoom"), menus_.settings_.minimap_zoom, menus_.settings_.minimap_zoom);
        body += toggle_row("minimap-centered", "", "Minimap centered",
                           menus_.settings_.minimap_centered);
        body += std::format(
            "<div class='st-row'><label for='minimap-size' class='st-row-label es-text'>{}</label>"
            "<div class='st-ctrl'><span class='st-tracer-value es-muted' id='minimap-size-value'>{:.2f}</span>"
            "<input id='minimap-size' field='minimap-size' type='range' "
            "class='st-map-density' min='0.8' max='1.2' step='0.01' value='{}'/></div></div>",
            t("Minimap size"), menus_.settings_.minimap_size, menus_.settings_.minimap_size);
        body += toggle_row("minimap-cones", "", "Minimap vision cones",
                           menus_.settings_.minimap_vision_cones);
        body += toggle_row("minimap-drill-enemies", "", "Show drill enemies on minimap",
                           menus_.settings_.minimap_drill_enemies);
        auto& tracers = menus_.settings_.tracers;
        body += std::format(
            "<div class='st-row'><span class='st-row-label es-text'>{}</span>"
            "<button action='tracer-expand' class='es-control' aria-expanded='{}'>{}</button></div>",
            t("Advanced bullet tracers"), tracer_controls_open_, t(tracer_controls_open_ ? "Close" : "Open"));
        if (tracer_controls_open_) {
            // app/advanced-tracers.js:21-33 at 91eb5be.
            body += "<div class='st-tracer-settings'>";
            video_choices("Appearance", "tracer-mode", int(tracers.custom),
                          std::array{"Original", "Custom"}, std::array{0, 1});
            body += "<div class='st-row'><span class='st-row-label es-text'>" + t("Reset tracers") +
                    "</span><button action='tracer-reset' class='es-control'>" + t("Reset") + "</button></div>";
            if (tracers.custom) {
                const auto tracer_controls = [&](int index) {
                    const auto& look = tracers.look(index);
                    const bool skin = index >= 2;
                    const auto field = std::to_string(index);
                    body += toggle_row("tracer-use", field, skin ? "Use skin tracer" : "Enabled",
                                       look.enabled);
                    body += std::format(
                        "<div class='st-row'><label for='tracer-color-{}' class='st-row-label'>{}</label>"
                        "<input type='text' id='tracer-color-{}' field='tracer:{}:color' "
                        "class='st-input es-input' maxlength='7' value='{}'/></div>",
                        index, t("Color"), index, index, look.color);
                    for (const auto& range : tracer_ranges) {
                        if (range.value == &TracerLook::chance && (skin || !look.random)) continue;
                        body += std::format(
                            "<div class='st-row'><label for='tracer-{}-{}' class='st-row-label'>{}</label>"
                            "<span class='st-tracer-value es-muted' id='tracer-value-{}-{}'>{}</span>"
                            "<input type='range' id='tracer-{}-{}' field='tracer:{}:{}' "
                            "class='st-map-density' min='{}' max='{}' step='{}' value='{}'/></div>",
                            index, range.key, t(range.label), index, range.key,
                            tracer_value_label(range, look.*range.value), index, range.key, index, range.key,
                            range.min, range.max, range.step, look.*range.value);
                    }
                    if (!skin) {
                        body += std::format(
                            "<div class='st-row'><label for='tracer-frequency-{}' class='st-row-label'>{}</label>"
                            "<select id='tracer-frequency-{}' class='es-control' field='tracer:{}:frequency'>",
                            index, t("Frequency"), index, index);
                        for (int frequency = 1; frequency <= 11; ++frequency) {
                            const bool selected = look.random ? frequency == 11 : frequency == look.frequency;
                            const auto label = frequency == 11 ? t("Random") : frequency == 1
                                ? t("Every bullet") : std::format("Every {} bullets", frequency);
                            body += std::format(
                                "<option value='{}' {}>{}</option>", frequency,
                                selected ? "selected" : "", label);
                        }
                        body += "</select></div>";
                    }
                };
                body += "<div class='st-tracer-grid'>";
                for (int index = 0; index < 2; ++index) {
                    body += "<div class='st-tracer-column'><h3>" +
                        t(index == 0 ? "Your shots" : "Enemy shots") + "</h3>";
                    tracer_controls(index);
                    body += "</div>";
                }
                body += "</div><h3>" + t("Skin tracers") + "</h3><div class='st-tracer-grid'>";
                for (int index = 0; index < int(std::size(tracer_skins)); ++index) {
                    const auto& skin = tracer_skins[index];
                    body += std::format("<div class='st-tracer-column'><h4>{} {}</h4>",
                                        t(skin.label), t(skin.weapon));
                    tracer_controls(index + 2);
                    body += "</div>";
                }
                body += "</div>";
            }
            body += "</div>";
        }
        video_choices("Damage effect", "vid-headshot-effect",
                      menus_.settings_.headshot_effect == HeadshotEffect::blood ? 1 : 2,
                      std::array{"Blood", "Sparks"}, std::array{1, 2});
        if constexpr (legacy_video_controls_enabled) {
        body += toggle_row("vid-valorant-lighting", "", "Valorant lighting",
                           menus_.settings_.valorant_lighting);
        // port: app/video-settings.js:101-105 @91eb5be.
        video_choices("Sky background", "vid-skybox", menus_.settings_.skybox ? 1 : 0,
                      std::array{"Original", "Autumn Field"}, std::array{0, 1});
        }
        body += std::format("<h2 class='st-section-title st-section-gap'>{}</h2>", t("Stats"));
        body += "<div class='st-row'><span class='st-row-label es-text'>" +
                t("Network buffering") + "</span><div class='st-seg'>";
        const std::array<const char*, 3> buffering_labels{"Minimum", "Moderate", "Maximum"};
        for (int b = 0; b < 3; ++b) {
            body += std::format(
                "<button action='vid-buffering' index='{}' class='es-control {}'>{}</button>",
                b, menus_.settings_.network_buffering == b ? "es-red-wash" : "", t(buffering_labels[b]));
        }
        body += "</div></div>";
        body += toggle_row("vid-network-rtt", "", "Network RTT", menus_.settings_.show_network_rtt);
        body += toggle_row("vid-packet-loss", "", "Packet loss", menus_.settings_.show_packet_loss);
        video_choices("Shooting error graph", "vid-shot-graph", int(menus_.settings_.shot_graph),
                      std::array{"Off", "Graph", "Graph + numbers"}, std::array{0, 1, 2});
        video_choices("Movement HUD", "vid-movement-hud", int(menus_.settings_.movement_hud),
                      std::array{"Off", "HUD", "HUD + Pacer"}, std::array{0, 1, 2});
        body += "<h2 class='st-section-title st-section-gap'>" + t("Pre-aim aids") + "</h2>";
        body += "<div class='st-row'><span class='st-row-label es-text'>" +
                t("Preset") + "</span><div class='st-seg'>";
        constexpr std::array<std::pair<const char*, const char*>, 4> aid_presets{
            {{"off", "Off"}, {"easy", "Easy mode"}, {"hard", "Hard mode"}, {"all", "All on"}}};
        for (const auto& [key, label] : aid_presets) {
            const auto preset = angle_aids_preset(key);
            const bool active = menus_.settings_.easy_angle_aids == preset.easy &&
                                menus_.settings_.angle_aids == preset.other;
            body += std::format(
                "<button action='aid-preset' field='{}' class='es-control {}'>{}</button>",
                key, active ? "es-red-wash" : "", t(label));
        }
        body += "</div></div>";
        body += "<div class='st-tracer-grid'>";
        for (const bool easy : {true, false}) {
            const auto& aids = easy ? menus_.settings_.easy_angle_aids : menus_.settings_.angle_aids;
            const auto group = easy ? "easy" : "other";
            body += "<div class='st-tracer-column'><h3>" +
                t(easy ? "Easy drills" : "Other drills") + "</h3>";
            body += toggle_row("aid-order", group, "Kill order", aids.kill_order);
            body += toggle_row("aid-height", group, "Crosshair guide line", aids.height_tick);
            body += toggle_row("aid-xray", group, "Next bot through walls", aids.next_bot_xray);
            body += "</div>";
        }
        body += "</div></div></div>";
    } else if (active_tab == 4) {
        body += "<div class='st-columns st-media-columns'><div class='st-col'><h2 class='st-section-title'>" +
                t("Volume") + "</h2>";
        const int master_pct = int(std::lround(menus_.settings_.volume * 100.0f));
        const int sfx_pct = int(std::lround(menus_.ui_prefs_.sfx_volume * 100.0f));
        const int announcer_pct = int(std::lround(menus_.settings_.announcer_volume * 100.0f));
        const int ambience_pct = int(std::lround(menus_.settings_.ambience_volume * 100.0f));
        body += num_row("vol-master", "Master volume",
                        std::format("{}%", master_pct), std::format("{}", master_pct), -10, 10);
        body += num_row("vol-sfx", "SFX volume",
                        std::format("{}%", sfx_pct), std::format("{}", sfx_pct), -10, 10);
        body += chat_row(*find_chat_option("sound"));
        body += chat_row(*find_chat_option("volume"));
        body += "</div><div class='st-col'><h2 class='st-section-title'>" +
                t("Audio mix") + "</h2>";
        body += num_row("vol-announcer", "Announcer volume",
                        std::format("{}%", announcer_pct), std::format("{}", announcer_pct), -10, 10);
        body += toggle_row("streak-announcements", "", "Kill streak announcements",
                           menus_.settings_.streak_announcements);
        body += toggle_row("match-title-sound", "", "Match title sound",
                           menus_.settings_.match_title_sound);
        body += num_row("vol-ambience", "Map ambience",
                        std::format("{}%", ambience_pct), std::format("{}", ambience_pct), -10, 10);
        body += "</div></div>";
    } else if (active_tab == chat_tab) {
        if (!document_->GetElementById("chat-settings-end")) chat_reset_confirm_ = false;
        const auto& settings = menus_.settings_;
        const auto& chat = settings.chat;
        const auto heading = [&](std::string_view title) {
            body += std::format("<h2 class='st-section-title'>{}</h2>", t(title));
        };
        const auto group = [&](ChatGroup group_id) {
            heading(chat_group_names[static_cast<std::size_t>(group_id)]);
            for (const auto& option : chat_options) {
                if (option.group == group_id) body += chat_row(option);
            }
        };
        const auto list_row = [&](std::string_view name, const char* action, std::size_t index,
                                  std::string_view button, int list) {
            body += std::format(
                "<div class='st-row'><span class='st-chat-list-name es-text'>{}</span>"
                "<button action='{}' field='{}' index='{}' class='es-control'>{}</button></div>",
                markup(name), action, list, index, t(button));
        };
        const auto words = [&](int list, std::string_view title, const std::vector<std::string>& entries) {
            heading(title);
            const auto id = chat_word_fields[list];
            body += std::format(
                "<div class='st-row st-chat-input-row'><input id='{}' class='st-chat-input es-input' type='text' "
                "maxlength='60' aria-label='{}' placeholder='{}'/>"
                "<button action='chat-add-word' index='{}' class='es-control' {}>{}</button></div>",
                id, t(title), t("Add a word or phrase"), list,
                entries.size() >= chat_word_caps[list] ? "disabled" : "", t("Add"));
            for (std::size_t i = 0; i < entries.size(); ++i) {
                list_row(entries[i], "chat-remove-word", i, "Remove", list);
            }
        };

        body += "<div class='st-columns st-media-columns st-chat-columns'><div class='st-col'>";
        group(ChatGroup::channels);
        group(ChatGroup::messages);
        heading("Quick chat");
        for (std::size_t i = 0; i < chat.presets.size(); ++i) {
            body += std::format(
                "<div class='st-row st-chat-input-row'><label for='chat-preset-{}' class='st-row-label es-text'>{}</label>"
                "<input id='chat-preset-{}' field='chat-preset' index='{}' type='text' maxlength='100' "
                "class='st-chat-input es-input'/></div>",
                i, t(chat_preset_labels[i]), i, i);
        }
        words(0, "Filtered words", chat.filters);

        body += "</div><div class='st-col'>";
        group(ChatGroup::sound);
        group(ChatGroup::look);
        body += toggle_row("chat-visible", "", "Keep chat visible", settings.keep_match_chat_visible);
        body += std::format(
            "<div class='st-row'><span class='st-row-label es-text'>{}</span>"
            "<button action='chat-color' index='-1' class='es-control {}'>{}</button></div>"
            "<div class='st-row st-chat-swatches'>", t("Name color"),
            settings.chat_name_rgb == 0 ? "es-red-wash" : "", t("Use default color"));
        for (std::size_t i = 0; i < chat_swatches.size(); ++i) {
            const auto rgb = chat_swatches[i];
            body += std::format(
                "<button action='chat-color' index='{}' class='st-chat-swatch es-control {}' "
                "aria-label='#{:06X}'><span style='background-color:#{:06x};'></span></button>",
                i, settings.chat_name_rgb == rgb ? "es-red-wash" : "", rgb, rgb);
        }
        body += "</div>";
        group(ChatGroup::privacy);
        words(1, "Watch words", chat.watch);
        heading("Blocked players");
        if (chat.blocked.empty()) {
            body += std::format("<div class='st-row'><span class='es-muted'>{}</span></div>",
                                t("No blocked players"));
        }
        for (std::size_t i = 0; i < chat.blocked.size(); ++i) {
            const auto& player = chat.blocked[i];
            list_row(player.name.empty() ? player.id : player.name, "chat-unblock", i, "Unblock", 0);
        }
        body += "<div class='st-row'><div class='st-ctrl'>";
        if (chat_reset_confirm_) {
            body += std::format(
                "<button action='chat-reset-cancel' class='es-control'>{}</button>"
                "<button action='chat-reset-confirm' class='es-primary'>{}</button>",
                t("Cancel"), t("Confirm reset"));
        } else {
            body += std::format("<button action='chat-reset' class='es-control'>{}</button>",
                                t("Reset chat settings"));
        }
        body += "</div></div></div></div><div id='chat-settings-end'></div>";
    } else if (active_tab == 6) {
        body += std::format("<h2 class='st-section-title'>{}</h2><div id='theme-grid'>", t("Theme"));
        const auto& saved = menus_.ui_prefs_.theme;
        const std::string_view selected = saved == "System" ? std::string_view(saved) : resolve_theme(saved, true).name;
        const auto card = [&](std::string_view name, const std::string& screens) {
            body += std::format("<button action='theme-pick' field='{}' class='theme-card {}'>{}</button>",
                                name, selected == name ? "on" : "", screens);
        };
        card("System", std::format("{}<span class='theme-half'>{}</span>", theme_preview(themes.front(), t("System")),
                                   theme_preview(themes.back(), t("System"))));
        for (const auto& theme : themes) {
            card(theme.name, theme_preview(theme, theme.name));
        }
        body += "</div>";
    } else if (active_tab == 5) {
        body += std::format("<h2 class='st-section-title'>{}</h2>", t("Interface language"));
        body += "<div class='lang-grid'>";
        for (const auto& loc : supported_locales) {
            const bool active = loc.id == menus_.ui_prefs_.language;
            body += std::format(
                "<button action='lang-pick' field='{}' class='lang-card es-control {}' "
                "aria-pressed='{}'>{}</button>",
                loc.id, active ? "es-red-wash" : "", active ? "true" : "false",
                markup(loc.native_name));
        }
        body += "</div>";
    }

    auto* import_dialog = document_->GetElementById("ov-dialog");
    const bool import_was_open = import_dialog->IsClassSet("is-open");
    import_dialog->SetClass("is-open", openvaim_import_open_);
    if (openvaim_import_open_) {
        set_text(document_, "ov-title", t("Import OpenVAIM settings"));
        document_->GetElementById("ov-close")->SetAttribute("aria-label", t("Close"));
        std::string report;
        if (!openvaim_status_.empty()) report += "<p class='es-soft'>" + t(openvaim_status_) + "</p>";
        if (openvaim_preview_ && openvaim_preview_->found && openvaim_status_.empty()) {
            const auto& p = *openvaim_preview_;
            const auto skins = p.ui.contains("skins") ? p.ui["skins"].size() : 0;
            const auto add_count = [&](const char* label, std::size_t count, std::size_t skipped = 0) {
                report += std::format("<div class='vi-change'><span>{}</span><strong>{}{}</strong></div>",
                    t(label), count, skipped ? std::format(" ({} {})", skipped, t("Skipped")) : "");
            };
            add_count("Settings", p.settings.size() + p.ui.size() - (p.ui.contains("skins") ? 1 : 0));
            add_count("Skins", skins);
            add_count("Playlists", p.playlists.size());
            add_count("Creator recordings", p.runs.size(), p.runs_skipped);
            add_count("Creator drafts", p.drafts.size(), p.drafts_skipped);
            add_count("Practice history", p.history.size(), p.history_skipped);
        }
        report += "<div class='vi-actions'>";
        if (openvaim_preview_ && openvaim_preview_->found && !openvaim_preview_->applied && openvaim_status_.empty()) {
            report += "<button action='ov-confirm' class='es-primary'>" + t("Import") + "</button>";
        }
        if (Menus::lobby_capture_view() != "openvaim-import" && pending_migration_exists(player_data_root())) {
            report += "<button action='ov-remove' class='es-quiet'>" + t("Cancel import") + "</button>";
        }
        report += "</div>";
        set_text(document_, "ov-body", report);
        if (!import_was_open) document_->GetElementById("ov-close")->Focus();
    }
    if (scroll_body) {
        const auto scroll = scroll_body->GetScrollTop();
        const auto suppress = suppress_blur_commit_;
        // RmlUi blurs removed inputs during a rebuild. Keep their drafts until a user commits.
        suppress_blur_commit_ = suppress || !chat_focus_id.empty();
        const bool rebuilt = set_text_if_changed(*scroll_body, "<div class='st-page'>" + body + "</div>");
        suppress_blur_commit_ = suppress;
        if (rebuilt && active_tab == chat_tab && !tab_changed) pending_scroll_ = scroll;
    }
    if (active_tab == chat_tab) {
        const auto restore_input = [&](const std::string& id, const std::string& value) {
            auto* input = static_cast<Rml::ElementFormControl*>(document_->GetElementById(id));
            if (!input || input == ui_.context().GetFocusElement()) return;
            const bool restore_focus = id == chat_focus_id;
            const auto& text = restore_focus ? chat_focus_text : value;
            if (input->GetValue() != text) input->SetValue(text);
            if (restore_focus) input->Focus(chat_focus_keyboard);
        };
        const auto& presets = menus_.settings_.chat.presets;
        for (std::size_t i = 0; i < presets.size(); ++i) {
            restore_input(std::format("chat-preset-{}", i), presets[i]);
        }
        for (std::size_t i = 0; i < chat_word_fields.size(); ++i) {
            restore_input(chat_word_fields[i], chat_word_drafts_[i]);
        }
    }
    if (active_tab == 3) {
        // Keep the FPS fields in the existing DOM so a blur can move focus to the other field.
        const auto set_limit = [&](const char* id, int limit) {
            auto* input = static_cast<Rml::ElementFormControl*>(document_->GetElementById(id));
            if (input && input != ui_.context().GetFocusElement()) input->SetValue(std::to_string(limit));
        };
        set_limit("fps-cap", menus_.settings_.cap);
        set_limit("fps-background-cap", menus_.settings_.max_fps_background);
        if (auto* presets = document_->GetElementById("fps-presets")) {
            for (int i = 0; i < presets->GetNumChildren(); ++i) {
                auto* button = presets->GetChild(i);
                button->SetClass("es-red-wash", button->GetAttribute<int>("index", -1) == menus_.settings_.cap);
            }
        }
    }
    if (const auto keyboard = std::exchange(pending_theme_focus_, std::nullopt)) {
        if (auto* chosen = document_->QuerySelector(".theme-card.on")) {
            chosen->Focus(*keyboard);
        }
    }
    if (tab_changed && scroll_body) {
        scroll_body->SetScrollTop(settings_scroll_[active_tab]);
    }
    if (!num_edit_field_.empty()) {
        if (auto* input = document_->GetElementById("active-num-input")) {
            input->Focus();
        }
    }
}

bool PlayerScreens::handle_settings_action(const std::string& action, Rml::Element* element)
{
    const int index = element->GetAttribute<int>("index", -1);
    const std::string field = element->GetAttribute<Rml::String>("field", {});
    auto& s = menus_.settings_;

    if (action == "aid-preset") {
        const auto preset = angle_aids_preset(field);
        s.easy_angle_aids = preset.easy;
        s.angle_aids = preset.other;
        menus_.save();
        return true;
    }
    if (action == "aid-order" || action == "aid-height" || action == "aid-xray") {
        auto& aids = field == "easy" ? s.easy_angle_aids : s.angle_aids;
        auto& value = action == "aid-order"  ? aids.kill_order
                    : action == "aid-height" ? aids.height_tick
                    : aids.next_bot_xray;
        value = !value;
        menus_.save();
        return true;
    }
    if (action == "vid-movement-hud" && index >= 0 && index < int(movement_hud_mode_names.size())) {
        s.movement_hud = static_cast<MovementHudMode>(index);
        menus_.save();
        return true;
    }
    if (action == "vid-shot-graph" && index >= 0 && index < int(shot_graph_mode_names.size())) {
        s.shot_graph = static_cast<ShotGraphMode>(index);
        menus_.save();
        return true;
    }
    if (action == "tracer-expand") {
        tracer_controls_open_ = !tracer_controls_open_;
        return true;
    }
    if (action.starts_with("tracer-")) {
        if (action == "tracer-mode") {
            s.tracers.custom = index == 1;
        } else if (action == "tracer-reset") {
            s.tracers = {};
            s.tracers.enabled = true;
        } else {
            double target{};
            if (!parse_double(field, target) || target < 0 ||
                target >= double(s.tracers.skins.size() + 2)) return false;
            auto& look = s.tracers.look(int(target));
            if (action == "tracer-use") {
                look.enabled = !look.enabled;
            }
        }
        menus_.save();
        return true;
    }
    if (action == "st-tab" && index >= 0 && index < int(settings_tabs.size())) {
        openvaim_import_open_ = false;
        openvaim_preview_.reset();
        if (index != chat_tab) chat_reset_confirm_ = false;
        menus_.settings_tab_ = index;
        menus_.binding_.clear();
        return true;
    }
    if (action == "chat-option") {
        const auto* option = find_chat_option(field);
        if (!option) return false;
        if (option->toggle()) {
            step_chat_option(s.chat, *option, 1);
        } else if (option->choices[0] && index >= option->low && index <= option->high) {
            s.chat.*option->value = index;
        }
        menus_.save();
        return true;
    }
    if (action == "chat-visible" || action == "chat-color") {
        if (action == "chat-visible") {
            s.keep_match_chat_visible = !s.keep_match_chat_visible;
        } else if (index >= -1 && index < int(chat_swatches.size())) {
            s.chat_name_rgb = index < 0 ? 0 : chat_swatches[index];
        }
        menus_.save();
        return true;
    }
    if (action == "chat-add-word") {
        if (index < 0 || index >= int(chat_word_fields.size())) return false;
        auto* input = static_cast<Rml::ElementFormControl*>(
            document_->GetElementById(chat_word_fields[index]));
        if (!input) return false;
        auto& list = index == 0 ? s.chat.filters : s.chat.watch;
        const auto draft = input->GetValue();
        const auto first = draft.find_first_not_of(" \t\r\n");
        if (first == std::string::npos || list.size() >= chat_word_caps[index]) return true;
        auto text = draft.substr(first, draft.find_last_not_of(" \t\r\n") - first + 1);
        if (std::ranges::find(list, text) == list.end()) {
            list.push_back(std::move(text));
            menus_.save();
        }
        input->SetValue("");
        return true;
    }
    if (action == "chat-remove-word" || action == "chat-unblock") {
        if (index < 0) return false;
        if (action == "chat-unblock") {
            if (index >= int(s.chat.blocked.size())) return false;
            s.chat.blocked.erase(s.chat.blocked.begin() + index);
        } else {
            auto& list = field == "0" ? s.chat.filters : s.chat.watch;
            if (index >= int(list.size())) return false;
            list.erase(list.begin() + index);
        }
        menus_.save();
        return true;
    }
    if (action == "chat-reset" || action == "chat-reset-cancel" || action == "chat-reset-confirm") {
        if (action == "chat-reset-confirm" && chat_reset_confirm_) {
            ChatSettings defaults;
            defaults.animate_names = !ui_reduced_motion();
            for (const auto& option : chat_options) s.chat.*option.value = defaults.*option.value;
            s.chat.presets = defaults.presets;
            s.keep_match_chat_visible = false;
            s.chat_name_rgb = 0;
            menus_.save();
        }
        chat_reset_confirm_ = action == "chat-reset";
        return true;
    }
    if (action == "num-edit" && !field.empty()) {
        num_edit_field_ = field;
        num_edit_text_.reset();
        return true;
    }
    if (action == "num-cancel") {
        num_edit_field_.clear();
        num_edit_text_.reset();
        return true;
    }
    if (action == "num-step" && !field.empty()) {
        const double delta = element->GetAttribute<double>("step", 0.0);
        if (field.starts_with("chat:")) {
            const auto* option = find_chat_option(std::string_view(field).substr(5));
            if (!option || option->toggle() || option->choices[0]) return false;
            step_chat_option(s.chat, *option, delta < 0.0 ? -1 : 1);
        } else if (field == "sens") {
            s.sensitivity = std::clamp(s.sensitivity + delta, 0.001, 10.0);
        } else if (field == "ads") {
            s.ads = std::clamp(s.ads + delta, 0.01, 10.0);
        } else if (field == "scope") {
            s.scope = std::clamp(s.scope + delta, 0.01, 10.0);
        } else if (field == "dpi") {
            s.dpi = std::clamp(s.dpi + int(std::lround(delta)), 50, 32000);
        } else if (field == "other-sens") {
            sens_other_value_ = std::clamp(sens_other_value_ + delta, 0.001, 100.0);
            return true;
        } else if (field == "background-cap") {
            s.max_fps_background = std::clamp(s.max_fps_background + int(std::lround(delta)), 1, 10000);
        } else if (field == "cap") {
            s.cap = std::clamp(s.cap + int(std::lround(delta)), 0, 10000);
        } else if (field == "vol-master") {
            s.volume = std::clamp(s.volume + float(delta) / 100.0f, 0.0f, 1.0f);
        } else if (field == "vol-sfx") {
            menus_.ui_prefs_.sfx_volume = std::clamp(
                menus_.ui_prefs_.sfx_volume + float(delta) / 100.0f, 0.0f, 1.0f);
            menus_.save_ui_prefs();
            return true;
        } else if (field == "vol-announcer") {
            s.announcer_volume = std::clamp(
                s.announcer_volume + float(delta) / 100.0f, 0.0f, 1.0f);
        } else if (field == "vol-ambience") {
            s.ambience_volume = std::clamp(
                s.ambience_volume + float(delta) / 100.0f, 0.0f, 1.0f);
        } else if (field.starts_with("xh:")) {
            const auto key = field.substr(3);
            auto& target = (key == "sniperDotThickness" || key == "sniperDotOpacity")
                ? s.crosshair : active_crosshair_node(s.crosshair, xh_scope_);
            double fallback = 1.0, low = 0.0, high = 10.0;
            if (key.ends_with("Opacity")) {
                fallback = key.starts_with("inner") ? 0.8 : key.starts_with("outer") ? 0.35 : 0.75;
                high = 1.0;
            } else if (key.ends_with("Length")) {
                fallback = key.starts_with("inner") ? 6.0 : 2.0;
                high = key.starts_with("inner") ? 20.0 : 10.0;
            } else if (key.ends_with("Offset")) {
                fallback = key.starts_with("inner") ? 3.0 : 10.0;
                high = key.starts_with("inner") ? 20.0 : 40.0;
            } else if (key.ends_with("Scale")) {
                fallback = 1.0;
                high = 3.0;
            } else if (key == "outlineThickness" || key == "centerDotThickness") {
                fallback = key == "outlineThickness" ? 1.0 : 2.0;
                high = 6.0;
            } else if (key == "sniperDotThickness") {
                fallback = 1.0;
                high = 4.0;
            }
            const double cur = target.value(key, fallback);
            target[key] = std::clamp(cur + delta, low, high);
        }
        menus_.save();
        return true;
    }
    if (action == "sens-ads-mode" && (index == 0 || index == 1)) {
        if (!s.sniper_ads_toggle) s.sniper_ads_toggle = s.ads_toggle;
        s.ads_toggle = (index == 1);
        menus_.save();
        return true;
    }
    if (action == "sens-sniper-mode" && (index == 0 || index == 1)) {
        s.sniper_ads_toggle = (index == 1);
        menus_.save();
        return true;
    }
    if (action == "sens-scope-zoom" && (index == 0 || index == 1)) {
        s.scope_zoom_key_only = (index == 1);
        menus_.save();
        return true;
    }
    if (action == "view-hand" && (index == 0 || index == 1)) {
        s.left_handed = (index == 1);
        menus_.save();
        return true;
    }
    if (action == "sens-auto-rescope" && (index == 0 || index == 1)) {
        s.auto_rescope_sniper = (index == 1);
        menus_.save();
        return true;
    }
    if (action == "sens-crouch-mode" && (index == 0 || index == 1)) {
        s.crouch_toggle = (index == 1);
        menus_.save();
        return true;
    }
    if (action == "scroll-jump" && index >= 0 && index <= 3) {
        s.scroll_jump = index;
        menus_.save();
        return true;
    }
    if (action == "scroll-cycle" && (index == 0 || index == 1)) {
        s.scroll_cycle = (index == 1);
        menus_.save();
        return true;
    }
    if ((action == "auto-equip-strongest" || action == "auto-equip-skip-melee") && (index == 0 || index == 1)) {
        (action == "auto-equip-strongest" ? s.auto_equip_strongest : s.auto_equip_skip_melee) = (index == 1);
        menus_.save();
        return true;
    }
    if (action == "sens-movement" && (index == 0 || index == 1)) {
        s.movement_ruleset = index == 1 ? "valorant" : "upstream";
        menus_.save();
        return true;
    }
    if (action == "sens-game" && !field.empty()) {
        sens_other_game_ = field;
        return true;
    }
    if (action == "sens-use-conv") {
        if (const auto* game = find_sens_game(sens_other_game_)) {
            const double val = convert_to_valorant_sens(sens_other_value_, game->yaw);
            if (val > 0.0) {
                s.sensitivity = std::clamp(std::round(val * 1000.0) / 1000.0, 0.001, 10.0);
                menus_.save();
                sens_status_ = std::format("Sensitivity set to {:.3f}.", s.sensitivity);
            }
        }
        return true;
    }
    if (action == "xh-bg-step" && !xh_backgrounds_.empty()) {
        auto current = std::ranges::find(xh_backgrounds_, menus_.ui_prefs_.crosshair_background,
                                         &CrosshairBackground::id);
        if (current == xh_backgrounds_.end()) {
            current = std::ranges::find(xh_backgrounds_, "dark", &CrosshairBackground::id);
        }
        const int size = static_cast<int>(xh_backgrounds_.size());
        const int i = int(current - xh_backgrounds_.begin());
        menus_.ui_prefs_.crosshair_background = xh_backgrounds_[(i + index + size) % size].id;
        menus_.save_ui_prefs();
        return true;
    }
    if (action == "xh-err") {
        xh_err_preview_ = !xh_err_preview_;
        return true;
    }
    if (action == "xh-pro") {
        xh_pro_open_ = true;
        xh_search_.clear();
        xh_pro_status_.clear();
        return true;
    }
    if (action == "xh-pro-close") return close_crosshair_picker();
    if (action == "xh-undo" && xh_undo_.restore(s.crosshair)) {
        num_edit_field_.clear();
        xh_status_ = "Crosshair restored.";
        menus_.save();
        return true;
    }
    if (action == "xh-copy-code") {
        Rml::GetSystemInterface()->SetClipboardText(encode_crosshair_code(s.crosshair));
        xh_status_ = "Crosshair code copied.";
        return true;
    }
    if (action == "xh-import-code") {
        if (auto code = decode_crosshair_code(xh_code_)) {
            apply_crosshair(std::move(*code));
            xh_status_ = "Crosshair imported.";
        } else {
            xh_status_ = "Enter a valid VALORANT crosshair code.";
        }
        return true;
    }
    if (index >= 0 && unsigned(index) < std::size(crosshair_presets)) {
        const auto& preset = crosshair_presets[index];
        if (action == "xh-preset-copy") {
            Rml::GetSystemInterface()->SetClipboardText(std::string(preset.code));
            xh_pro_status_ = "Crosshair code copied.";
            return true;
        }
        if (action == "xh-preset") {
            if (auto code = decode_crosshair_code(preset.code)) apply_crosshair(std::move(*code));
            close_crosshair_picker();
            return true;
        }
    }
    if (action == "xh-scope" && !field.empty()) {
        xh_scope_ = field;
        num_edit_field_.clear();
        return true;
    }
    if (action == "xh-color" && index >= 0 && index <= 8) {
        auto& cfg = active_crosshair_node(s.crosshair, xh_scope_);
        cfg["colorIndex"] = index;
        menus_.save();
        return true;
    }
    if (action == "xh-sniper-color" && index >= 0 && index <= 8) {
        s.crosshair["sniperColorIndex"] = index;
        menus_.save();
        return true;
    }
    if (action == "xh-root-toggle" && !field.empty()) {
        s.crosshair[field] = !s.crosshair.value(field, field != "advancedOptions" &&
                                                field != "primaryOnShotguns");
        menus_.save();
        return true;
    }
    if (action == "xh-toggle" && !field.empty()) {
        auto& cfg = active_crosshair_node(s.crosshair, xh_scope_);
        const bool fallback = field != "centerDot" && field != "overrideErrorOffset" &&
            !field.ends_with("VerticalSeparate") && field != "innerMovementError";
        cfg[field] = !cfg.value(field, fallback);
        menus_.save();
        return true;
    }
    if (action == "kb-bind" && !field.empty() && (index == 0 || index == 1)) {
        menus_.binding_ = field;
        menus_.bind_slot_ = static_cast<unsigned>(index);
        return true;
    }
    if (action == "vid-competitive-low") {
        apply_competitive_low_profile(s);
        menus_.save();
        return true;
    }
    if constexpr (!legacy_video_controls_enabled) {
        if (action == "vid-preset" || action == "vid-lamps" ||
            action == "vid-map-textures" || action == "vid-sun-shadows" ||
            action == "vid-map-culling" || action == "vid-valorant-lighting" ||
            action == "vid-skybox" || action == "vid-shadow-cascades" ||
            action == "vid-ssao" || action == "vid-map-vfx" ||
            action == "vid-agent-shadows" || action == "vid-profile-passes") return false;
    }
    if (action == "vid-preset" && index >= 0 && index <= 3) {
        constexpr std::array presets{GraphicsPreset::compat, GraphicsPreset::performance,
                                     GraphicsPreset::balanced, GraphicsPreset::quality};
        apply_graphics_preset(s, presets[index]);
        menus_.save();
        return true;
    }
    if (action == "vid-interface" && (index == 0 || index == 1)) {
        s.interface_mode = index == 1 ? InterfaceMode::performance : InterfaceMode::enhanced;
        menus_.save();
        return true;
    }
    if (action == "vid-display" && index >= 0 && index <= 2) {
        s.fullscreen = index == 2;
        s.borderless = index != 1;
        menus_.save();
        return true;
    }
    if (action == "vid-monitor" && index >= 1) {
        s.monitor = index;
        menus_.save();
        return true;
    }
    if (action == "vid-background-limit") {
        s.limit_fps_background = !s.limit_fps_background;
        menus_.save();
        return true;
    }
    if (action == "vid-cap" && index >= 0) {
        s.cap = index;
        menus_.save();
        return true;
    }
    if (action == "vid-aa" && index >= 0 && index <= 3) {
        s.anti_aliasing = index;
        menus_.save();
        return true;
    }
    if (action == "vid-aspect" && index >= 0 && index <= 2) {
        s.aspect_method = std::array{"fill", "letterbox", "valorant"}[static_cast<std::size_t>(index)];
        menus_.save();
        return true;
    }
    if (action == "vid-scaling" && (index == 0 || index == 1)) {
        s.screen_scaling = index == 1 ? "fit" : "stretch";
        menus_.save();
        return true;
    }
    if (action == "vid-resolution" && index >= 0 &&
        index <= static_cast<int>(resolution_options.size())) {
        s.resolution_width = index ? resolution_options[static_cast<std::size_t>(index - 1)][0] : 0;
        s.resolution_height = index ? resolution_options[static_cast<std::size_t>(index - 1)][1] : 0;
        menus_.save();
        return true;
    }
    if (action == "vid-render-scale" && index >= 0 &&
        index < static_cast<int>(render_scale_options.size())) {
        s.render_scale = render_scale_options[static_cast<std::size_t>(index)];
        menus_.save();
        return true;
    }
    if (action == "vid-lamps" && (index == 0 || index == 1)) {
        s.few_map_lamps = index == 1;
        menus_.save();
        return true;
    }
    if (action == "vid-map-textures" && (index == 0 || index == 1)) {
        s.flat_map_textures = index == 1;
        menus_.save();
        return true;
    }
    if (action == "vid-sun-shadows") {
        s.sun_shadows = !s.sun_shadows;
        menus_.save();
        return true;
    }
    if (action == "vid-map-culling") {
        s.map_culling = !s.map_culling;
        menus_.save();
        return true;
    }
    if (action == "vid-profile-passes") {
        s.profile_passes = !s.profile_passes;
        menus_.save();
        return true;
    }
    if (action == "vid-bot-ragdoll") {
        s.bot_ragdoll = !s.bot_ragdoll;
        menus_.save();
        return true;
    }
    if (action == "vid-performance-counter" && index >= 0 && index <= 2) {
        s.performance_counter = index;
        menus_.save();
        return true;
    }
    if (action == "vid-af" && (index == 1 || index == 2 || index == 4 || index == 8 || index == 16)) {
        s.anisotropic_filtering = index;
        menus_.save();
        return true;
    }
#ifdef AIMVAL_FRAME_WARP
    if (action == "vid-frame-warp") {
        s.frame_warp = !s.frame_warp;
        menus_.save();
        return true;
    }
#endif
    if (action == "vid-reflex" && index >= 0 && index <= 2) {
        s.reflex = index;
        menus_.save();
        return true;
    }
    if (action == "vid-highlight" && index >= 0 && index <= 3) {
        s.enemy_highlight = index;
        menus_.save();
        return true;
    }
    if (action == "minimap-rotate") {
        s.minimap_rotates = !s.minimap_rotates;
        menus_.save();
        return true;
    }
    if (action == "minimap-centered") {
        s.minimap_centered = !s.minimap_centered;
        menus_.save();
        return true;
    }
    if (action == "minimap-drill-enemies") {
        s.minimap_drill_enemies = !s.minimap_drill_enemies;
        menus_.save();
        return true;
    }
    if (action == "minimap-cones") {
        s.minimap_vision_cones = !s.minimap_vision_cones;
        menus_.save();
        return true;
    }
    if (action == "vid-headshot-effect" && (index == 1 || index == 2)) {
        s.headshot_effect = index == 1 ? HeadshotEffect::blood : HeadshotEffect::sparks;
        menus_.save();
        return true;
    }
    if (action == "vid-vsync") {
        s.vsync = !s.vsync;
        menus_.save();
        return true;
    }
    if (action == "ctl-invert-y") {
        s.invert_mouse_y = !s.invert_mouse_y;
        menus_.save();
        return true;
    }
    if (action == "ctl-default-walk") {
        s.default_to_walk = !s.default_to_walk;
        menus_.save();
        return true;
    }
    if (action == "vid-valorant-lighting") {
        s.valorant_lighting = !s.valorant_lighting;
        menus_.save();
        return true;
    }
    if (action == "vid-skybox" && (index == 0 || index == 1)) {
        s.skybox = index == 1;
        menus_.save();
        return true;
    }
    if (action == "vid-shadow-cascades") {
        s.shadow_cascades = !s.shadow_cascades;
        menus_.save();
        return true;
    }
    if (action == "vid-ssao") {
        s.ssao = !s.ssao;
        menus_.save();
        return true;
    }
    if (action == "vid-map-vfx") {
        s.map_vfx = !s.map_vfx;
        menus_.save();
        return true;
    }
    if (action == "vid-agent-shadows" && index >= 0 && index <= 1) {
        s.agent_shadows = index;
        menus_.save();
        return true;
    }
    if (action == "vid-buffering" && index >= 0 && index <= 2) {
        s.network_buffering = index;
        menus_.save();
        return true;
    }
    if (action == "streak-announcements") {
        s.streak_announcements = !s.streak_announcements;
        menus_.save();
        return true;
    }
    if (action == "match-title-sound") {
        s.match_title_sound = !s.match_title_sound;
        menus_.save();
        return true;
    }
    if (action == "preaim-analysis") {
        s.preaim_analysis = !s.preaim_analysis;
        menus_.save();
        return true;
    }
    if (action == "restart-death" || action == "restart-win") {
        auto& enabled = action == "restart-death" ? menus_.ui_prefs_.auto_restart_on_death
                                                   : menus_.ui_prefs_.auto_restart_on_win;
        enabled = !enabled;
        menus_.save_ui_prefs();
        return true;
    }
    if (action == "skip-death") {
        s.skip_death_cam = !s.skip_death_cam;
        menus_.save();
        return true;
    }
    if (action == "share-ranked-replays") {
        s.share_ranked_replays = !s.share_ranked_replays;
        menus_.save();
        return true;
    }
    if (action == "discord-presence") {
        s.discord_presence = !s.discord_presence;
        menus_.save();
        return true;
    }
    if (action == "vid-network-rtt") {
        s.show_network_rtt = !s.show_network_rtt;
        menus_.save();
        return true;
    }
    if (action == "vid-packet-loss") {
        s.show_packet_loss = !s.show_packet_loss;
        menus_.save();
        return true;
    }
    if (action == "theme-pick" && !field.empty()) {
        if (ui_.context().GetFocusElement() == element) {
            pending_theme_focus_ = element->IsPseudoClassSet("focus-visible");
        }
        menus_.ui_prefs_.theme = field;
        menus_.save_ui_prefs();
        return true;
    }
    if (action == "lang-pick" && !field.empty()) {
        menus_.ui_prefs_.language = normalize_locale(field);
        menus_.save_ui_prefs();
        reload_locale();
        return true;
    }
    if (action == "ov-open") {
        openvaim_import_open_ = true;
        openvaim_preview_.reset();
        openvaim_status_.clear();
        try {
            if (pending_migration_exists(player_data_root())) {
                openvaim_status_ = "Import scheduled for next launch.";
                return true;
            }
            openvaim_preview_ = preview_upstream_profile(upstream_profile_root(), player_data_root());
            if (openvaim_preview_->found) *openvaim_preview_ = preview_migration_missing(player_data_root(), *openvaim_preview_);
            if (!openvaim_preview_->found) openvaim_status_ = "OpenVAIM profile not found.";
            else if (openvaim_preview_->applied) openvaim_status_ = "This profile was already imported.";
            else if (openvaim_preview_->settings.empty() && openvaim_preview_->ui.empty() && openvaim_preview_->playlists.empty() && openvaim_preview_->runs.empty() && openvaim_preview_->drafts.empty() && openvaim_preview_->history.empty()) openvaim_status_ = "No eligible items to import.";
        } catch (const std::exception&) {
            openvaim_status_ = "Could not read the OpenVAIM profile.";
        }
        return true;
    }
    if (action == "ov-remove") {
        try {
            cancel_pending_migration(player_data_root());
            openvaim_status_ = "Import canceled.";
        } catch (const std::exception&) {
            openvaim_status_ = "Could not cancel the import.";
        }
        return true;
    }
    if (action == "ov-cancel") {
        openvaim_import_open_ = false;
        openvaim_preview_.reset();
        return true;
    }
    if (action == "ov-confirm") {
        if (openvaim_preview_ && openvaim_preview_->found && !openvaim_preview_->applied && openvaim_status_.empty()) {
            try {
                queue_pending_migration(player_data_root(), *openvaim_preview_);
                openvaim_status_ = "Import scheduled for next launch.";
            } catch (const std::exception&) {
                openvaim_status_ = "Could not schedule the import.";
            }
        }
        return true;
    }
    if (action == "vi-revert") {
        try {
            s = undo_valorant_import(menus_.path_, menus_.default_settings_);
            enforce_competitive_lighting(s);
            menus_.save();
        } catch (const std::exception& error) {
            // The wizard has the status line, so a failed undo is never silent.
            open_import_wizard();
            import_.status = error.what();
            import_.dirty = true;
        }
        return true;
    }
    if (action == "welcome-open") {
        open_welcome(false, false);
        return true;
    }
    if (action == "vi-open") {
        openvaim_import_open_ = false;
        openvaim_preview_.reset();
        open_import_wizard();
        return true;
    }
    return false;
}

void PlayerScreens::apply_crosshair(nlohmann::json crosshair)
{
    if (!xh_undo_.apply(menus_.settings_.crosshair, std::move(crosshair))) return;
    xh_scope_ = "primary";
    xh_status_.clear();
    num_edit_field_.clear();
    menus_.save();
}

bool PlayerScreens::close_crosshair_picker()
{
    if (!xh_pro_open_) return false;
    xh_pro_open_ = false;
    document_->GetElementById("xh-pro-dialog")->SetClass("is-open", false);
    if (auto* button = document_->GetElementById("xh-pro")) button->Focus();
    update_ = true;
    return true;
}

void PlayerScreens::handle_input_commit(Rml::Element* element, bool blur_only)
{
    if (!element) {
        return;
    }
    const std::string field = element->GetAttribute<Rml::String>("field", {});
    if (element->GetTagName() != "input" &&
        !(element->GetTagName() == "select" && (field.starts_with("tracer:") ||
            field == "xh-background" || field == "xh-local"))) return;
    auto* control = dynamic_cast<Rml::ElementFormControl*>(element);
    const std::string raw = control ? control->GetValue()
                                    : element->GetAttribute<Rml::String>("value", {});
    if (field.empty()) {
        return;
    }
    if (field == "xh-search") {
        xh_search_ = raw;
        update_ = true;
        return;
    }
    if (field == "xh-code") {
        xh_code_ = raw;
        if (!blur_only) {
            handle_settings_action("xh-import-code", element);
            update_ = true;
        }
        return;
    }
    if (field == "xh-background") {
        if (std::ranges::find(xh_backgrounds_, raw, &CrosshairBackground::id)
            != xh_backgrounds_.end() && raw != menus_.ui_prefs_.crosshair_background) {
            menus_.ui_prefs_.crosshair_background = raw;
            menus_.save_ui_prefs();
            update_ = true;
        }
        return;
    }
    if (field == "xh-local") {
        double index{};
        if (parse_double(raw, index) && index >= 0 && index < xh_local_profiles_.profiles.size() &&
            std::floor(index) == index) {
            xh_local_choice_ = static_cast<int>(index);
            apply_crosshair(xh_local_profiles_.profiles[xh_local_choice_].crosshair);
            update_ = true;
        }
        return;
    }
    if (field == "chat-preset") {
        if (blur_only) return;
        auto& presets = menus_.settings_.chat.presets;
        const int index = element->GetAttribute<int>("index", -1);
        if (index >= 0 && index < int(presets.size()) && raw != presets[index]) {
            presets[index] = raw;
            menus_.save();
        }
        return;
    }
    if (field.starts_with("tracer:")) {
        const auto separator = field.find(':', 7);
        double target{};
        auto& tracers = menus_.settings_.tracers;
        if (separator == std::string::npos ||
            !parse_double(std::string_view(field).substr(7, separator - 7), target) ||
            target < 0 || target >= double(tracers.skins.size() + 2)) return;
        auto& look = tracers.look(int(target));
        const auto key = std::string_view(field).substr(separator + 1);
        if (key == "color") {
            if (!valid_tracer_color(raw) || raw == look.color) return;
            look.color = raw;
        } else if (key == "frequency") {
            double value{};
            if (target >= 2 || !parse_double(raw, value) || value < 1 || value > 11) return;
            const bool random = value == 11;
            update_ = look.random != random;
            look.random = random;
            if (!random) look.frequency = int(value);
        } else {
            const auto range = std::ranges::find(tracer_ranges, key, &TracerRange::key);
            double value{};
            if (range == std::end(tracer_ranges) || !parse_double(raw, value)) return;
            value = std::clamp(value, range->min, range->max);
            if (look.*range->value == value) return;
            look.*range->value = value;
            if (auto* label = document_->GetElementById(std::format("tracer-value-{}-{}", int(target), range->key)))
                label->SetInnerRML(tracer_value_label(*range, value));
        }
        menus_.save();
        return;
    }
    if (field == "minimap-zoom") {
        double value{};
        if (parse_double(raw, value)) {
            menus_.settings_.minimap_zoom = static_cast<float>(std::clamp(value, .5, 2.0));
            if (auto* label = document_->GetElementById("minimap-zoom-value"))
                label->SetInnerRML(std::format("{:.2f}", menus_.settings_.minimap_zoom));
            menus_.save();
        }
        return;
    }
    if (field == "minimap-size") {
        double value{};
        if (parse_double(raw, value)) {
            menus_.settings_.minimap_size = static_cast<float>(std::clamp(value, .8, 1.2));
            if (auto* label = document_->GetElementById("minimap-size-value"))
                label->SetInnerRML(std::format("{:.2f}", menus_.settings_.minimap_size));
            menus_.save();
        }
        return;
    }
    if (field == "vid-map-vfx-density") {
        if constexpr (!legacy_video_controls_enabled) return;
        double value{};
        if (parse_double(raw, value)) {
            const float density = static_cast<float>(std::clamp(value, 0.0, 1.0));
            if (menus_.settings_.map_vfx_density != density) {
                menus_.settings_.map_vfx_density = density;
                menus_.save();
            }
        }
        return;
    }
    if (field.starts_with("creator:")) {
        if (handle_creator_field(field, raw) && !blur_only) {
            update_ = true;
        }
        return;
    }
    if (field == "xh:color" || field == "xh:sniperColor") {
        if (valid_hex_color(raw)) {
            if (field == "xh:sniperColor") {
                menus_.settings_.crosshair["sniperColor"] = raw;
                menus_.settings_.crosshair["sniperColorIndex"] = 8;
            } else {
                auto& cfg = active_crosshair_node(menus_.settings_.crosshair, xh_scope_);
                cfg["color"] = raw;
                cfg["colorIndex"] = 8;
            }
            menus_.save();
        }
        if (!blur_only) {
            update_ = true;
        }
        return;
    }
    if (blur_only) {
        return;
    }
    if (field == "cap" || field == "background-cap") {
        auto& s = menus_.settings_;
        const bool background = field == "background-cap";
        int& limit = background ? s.max_fps_background : s.cap;
        const int next = parse_fps_limit(raw, limit, background ? 1 : 0);
        if (control) control->SetValue(std::to_string(next));
        if (limit != next) {
            limit = next;
            menus_.save();
            update_ = true;
        }
        return;
    }
    double val = 0.0;
    if (!parse_double(raw, val)) {
        num_edit_field_.clear();
        update_ = true;
        return;
    }
    auto& s = menus_.settings_;
    if (field.starts_with("chat:")) {
        if (const auto* option = find_chat_option(std::string_view(field).substr(5));
            option && !option->toggle() && !option->choices[0]) {
            s.chat.*option->value = int(std::lround(std::clamp(val, double(option->low), double(option->high))));
        }
    } else if (field == "sens") {
        s.sensitivity = std::clamp(val, 0.001, 10.0);
    } else if (field == "ads") {
        s.ads = std::clamp(val, 0.01, 10.0);
    } else if (field == "scope") {
        s.scope = std::clamp(val, 0.01, 10.0);
    } else if (field == "dpi") {
        s.dpi = std::clamp(int(std::lround(val)), 50, 32000);
    } else if (field == "other-sens") {
        sens_other_value_ = std::clamp(val, 0.001, 100.0);
        num_edit_field_.clear();
        update_ = true;
        return;
    } else if (field == "vol-master") {
        s.volume = std::clamp(float(val) / 100.0f, 0.0f, 1.0f);
    } else if (field == "vol-sfx") {
        menus_.ui_prefs_.sfx_volume = std::clamp(float(val) / 100.0f, 0.0f, 1.0f);
        menus_.save_ui_prefs();
        num_edit_field_.clear();
        update_ = true;
        return;
    } else if (field == "vol-announcer") {
        s.announcer_volume = std::clamp(float(val) / 100.0f, 0.0f, 1.0f);
    } else if (field == "vol-ambience") {
        s.ambience_volume = std::clamp(float(val) / 100.0f, 0.0f, 1.0f);
    } else if (field.starts_with("xh:")) {
        const auto key = field.substr(3);
        auto& target = (key == "sniperDotThickness" || key == "sniperDotOpacity")
            ? s.crosshair : active_crosshair_node(s.crosshair, xh_scope_);
        double high = 10.0;
        if (key.ends_with("Opacity")) {
            high = 1.0;
        } else if (key.ends_with("Length")) {
            high = key.starts_with("inner") ? 20.0 : 10.0;
        } else if (key.ends_with("Offset")) {
            high = key.starts_with("inner") ? 20.0 : 40.0;
        } else if (key.ends_with("Scale")) {
            high = 3.0;
        } else if (key == "outlineThickness" || key == "centerDotThickness") {
            high = 6.0;
        } else if (key == "sniperDotThickness") {
            high = 4.0;
        }
        target[key] = std::clamp(val, 0.0, high);
    }
    menus_.save();
    num_edit_field_.clear();
    update_ = true;
}

}
