#include "player_screens.hpp"
#include "collection_preview.hpp"
#include "title_brand.hpp"
#include "title_bar_links.hpp"
#include "../../apps/client/drill_recording.hpp"
#include "../../apps/client/drill_session.hpp"
#include "../../apps/client/online_session.hpp"
#include "../services/workshop_replay.hpp"
#include "duel_preview.hpp"
#include "buy_menu_view.hpp"
#include "equipment_icons.hpp"
#include "loading_motion.hpp"

#include "av/core/clock.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/net/map_assets.hpp"
#include "av/sim/scene_doc.hpp"
#include "updates.hpp"

#include <RmlUi/Core/Elements/ElementFormControl.h>
#include <RmlUi/Core/Elements/ElementFormControlSelect.h>
#include <RmlUi/Core/ElementText.h>
#include <RmlUi/Core/ElementUtilities.h>
#include <RmlUi/Core/StringUtilities.h>

#include "av/platform/window.hpp"
#include "av/render/d3d11_renderer.hpp"

#include <RmlUi/Core.h>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <icu.h>
#include <shellapi.h>
#include <windowsx.h>

#ifndef _WIN32
#include <SDL3/SDL_video.h>
#endif
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <format>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace aimval {

void PlayerScreens::add_coach_playlist(std::string coach, std::vector<std::string> codes)
{
    if (creator_download_.valid()) {
        creator_status_ = "Please wait for the current download.";
    } else {
        try {
            if (!av::sim::coach_playlist({}, coach, codes)) throw std::runtime_error("Invalid coach playlist");
            const auto folder = creator_folder();
            coach_download_ = CoachDownload{std::move(coach), std::move(codes), folder, lobby_data_dir()};
            creator_download_ = std::async(std::launch::async, [folder, codes = coach_download_->codes] {
                for (const auto& code : codes)
                    (void)av::workshop::prepare_play_copy(code, folder, av::workshop::download(code));
            });
            creator_status_ = "Downloading playlist...";
        } catch (const std::exception& error) {
            coach_download_.reset();
            creator_status_ = std::string("Download failed: ") + error.what();
        }
    }
    update_ = true;
}

// Windows asks apps to skip non-essential motion; AIMVAL_REDUCED_MOTION overrides it.
bool ui_reduced_motion()
{
    if (const char* value = std::getenv("AIMVAL_REDUCED_MOTION"); value && *value) {
        if (std::string_view(value) == "0") return false;
        if (std::string_view(value) == "1") return true;
    }
    BOOL animations = TRUE;
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0) && !animations;
}

namespace {

std::string gradient_name_markup(std::string_view text, const NameGradient& style, bool animate)
{
    std::string out;
    if (animate && style.animated) {
        out = std::format("<span style='font-effect: outline(1px #17191e);' class='moving-name' "
                          "data-first='{}' data-middle='{}' data-last='{}' "
                          "data-speed='{}' data-scale='{}' data-right='{}'>",
                          style[0], style[1], style[2], style.motion.speed, style.motion.scale, int(style.motion.right));
    } else {
        out = "<span style='font-effect: outline(1px #17191e);'>";
    }
    const auto count = std::ranges::count_if(text, [](char c) { return !utf8_continuation(c); });
    std::size_t index = 0;
    for (std::size_t start = 0; start < text.size(); ++index) {
        auto end = start + 1;
        while (end < text.size() && utf8_continuation(text[end])) ++end;
        const float position = count > 1 ? float(index) / float(count - 1) : .5f;
        out += std::format("<span style='color: #{:06x};'>{}</span>", gradient_rgb(style, position),
                           PlayerScreens::markup(text.substr(start, end - start)));
        start = end;
    }
    return out + "</span>";
}

void fit_menu_label(Rml::Element& label)
{
    auto* text = rmlui_dynamic_cast<Rml::ElementText*>(label.GetChild(0));
    const int width = static_cast<int>(label.GetBox().GetSize().x);
    if (!text || !label.GetFontFaceHandle() || width <= 0 ||
        label.GetAttribute<int>("data-fit-width", 0) == width) return;

    const auto full = label.GetAttribute<Rml::String>("aria-label",
        Rml::StringUtilities::DecodeRml(text->GetText()));
    auto fitted = full;
    if (Rml::ElementUtilities::GetStringWidth(&label, full) > width) {
        const std::string ellipsis = "…";
        auto* end = full.data() + full.size();
        do {
            end = Rml::StringUtilities::SeekBackwardUTF8(end - 1, full.data());
            fitted = std::string(full.data(), end) + ellipsis;
        } while (end > full.data() && Rml::ElementUtilities::GetStringWidth(&label, fitted) > width);
        if (Rml::ElementUtilities::GetStringWidth(&label, fitted) > width) fitted.clear();
        label.SetAttribute("aria-label", full);
    }
    const auto encoded = Rml::StringUtilities::EncodeRml(fitted);
    if (text->GetText() != encoded) text->SetText(encoded);
    label.SetAttribute("data-fit-width", width);
}

// port: app/theme-esports.css prefers-reduced-motion and AimVal's performance mode.
void apply_motion_classes(Rml::ElementDocument* document, bool performance)
{
    document->SetClass("es-ui-performance", performance);
    document->SetClass("es-ui-reduced-motion", ui_reduced_motion());
}

constexpr std::array<const char*, 5> type_names{"All types", "Aim", "Hold", "Flash", "Moment"};
constexpr std::array<std::string_view, 5> type_ids{"", "aim", "hold", "flash", "moment"};
constexpr std::array<const char*, 9> ranks{
    "Iron", "Bronze", "Silver", "Gold", "Platinum", "Diamond", "Ascendant", "Immortal", "Radiant"
};
constexpr std::array<const char*, 9> rank_classes{
    "es-rank-iron", "es-rank-bronze", "es-rank-silver", "es-rank-gold", "es-rank-platinum",
    "es-rank-diamond", "es-rank-ascendant", "es-rank-immortal", "es-rank-radiant"
};

std::string title_case(std::string_view text)
{
    std::string result(text);
    bool cap = true;
    for (char& ch : result) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (ch == '-' || ch == '_' || ch == ' ') {
            ch = ' ';
            cap = true;
        } else if (cap) {
            ch = static_cast<char>(std::toupper(uch));
            cap = false;
        } else {
            ch = static_cast<char>(std::tolower(uch));
        }
    }
    return result;
}

std::string type_label(std::string_view id)
{
    for (size_t i = 1; i < type_ids.size(); ++i) {
        if (type_ids[i] == id) {
            return type_names[i];
        }
    }
    return title_case(id);
}

std::string verdict_label(std::string_view end_reason)
{
    if (end_reason == "cleared") {
        return "Cleared";
    }
    if (end_reason == "died") {
        return "Eliminated";
    }
    if (end_reason == "time") {
        return "Time's up";
    }
    return "Results";
}

const char* document_name(Screen screen)
{
    switch (screen) {
    case Screen::drills: return "ui/screens/lobby.rml";
    case Screen::settings: return "ui/screens/settings.rml";
    case Screen::collection: return "ui/screens/collection.rml";
    case Screen::calibration: return "ui/screens/calibration_lab.rml";
    case Screen::agent_picker:
    case Screen::server_agent_picker: return "ui/screens/agent_picker.rml";
    case Screen::creator: return "ui/screens/creator.rml";
    case Screen::pause: return "ui/screens/pause.rml";
    case Screen::results: return "ui/screens/results.rml";
    case Screen::loading: return "ui/screens/loading.rml";
    case Screen::connecting: return "ui/screens/loading.rml";
    case Screen::online: return "ui/screens/online.rml";
    case Screen::duel_lobby: return "ui/screens/duel_lobby.rml";
    case Screen::servers: return "ui/screens/servers.rml";
    case Screen::online_hud: return "ui/screens/online_hud.rml";
    case Screen::duel_setups: return "ui/screens/duel_setups.rml";
    case Screen::combat_report: return "ui/screens/combat_report.rml";
    case Screen::match_overlay: return "ui/screens/match_overlay.rml";
    case Screen::buy_menu: return "ui/screens/buy_menu.rml";
    case Screen::duel_summary: return "ui/screens/duel_summary.rml";
    default: throw std::logic_error("No RmlUi document for this screen");
    }
}

}

std::string PlayerScreens::markup(std::string_view plain)
{
    return Rml::StringUtilities::EncodeRml(Rml::String(plain));
}

void PlayerScreens::update_combat_report()
{
    if (!document_) {
        return;
    }
    const auto& r = menus_.combat_report();
    set_text(document_, "cr-killer-agent", markup(r.killer_agent_name));
    set_text(document_, "cr-killer-name", markup(r.killer_player_name));
    set_text(document_, "cr-killer-hp", markup(combat_killer_status(r)));
    set_text(document_, "cr-killer-weapon", markup(r.killer_weapon_name));
    set_text(document_, "cr-reaction", r.killer_reaction_ms
        ? std::format("{} ms reaction", *r.killer_reaction_ms) : std::string{});

    const bool has_decal = has_asset("/ui/hud/combat_report/decal_corner.png");
    for (const char* id : {"cr-decal-left", "cr-decal-right"}) {
        if (auto* el = document_->GetElementById(id)) {
            el->SetProperty("display", has_decal ? "inline-block" : "none");
        }
    }
    const bool has_doll = has_asset("/ui/hud/combat_report/paperdoll_head.png") &&
                          has_asset("/ui/hud/combat_report/paperdoll_body.png") &&
                          has_asset("/ui/hud/combat_report/paperdoll_legs.png");
    const bool has_arrow_fill = has_asset("/ui/hud/combat_report/arrow_fill.png");
    const bool has_arrow_outline = has_asset("/ui/hud/combat_report/arrow_outline.png");

    std::string rows;
    for (const auto& opp : r.opponents) {
        const auto portrait = agent_portrait_texture(opp.agent_id, opp.agent_color);
        const auto weapon = combat_report_weapon_texture(opp.weapon_id);
        const auto portrait_rml = !has_asset(portrait)
            ? std::string()
            : std::format("<img class='cr-opp-portrait' src='{}'/>", portrait);
        const auto weapon_rml = !has_asset(weapon)
            ? std::string()
            : std::format("<img class='cr-opp-weapon' src='{}'/>", weapon);
        // ParticipantCombatInteractionWidget_Desktop keeps doll regions cream: 100% when hit, 50% when unhit.
        const auto off_cls = [](int hits, const char* cls) { return hits > 0 ? "" : cls; };
        const auto doll_rml = [&](const char* side_cls, const CombatHitBreakdown& hits) {
            if (!has_doll) {
                return std::string();
            }
            return std::format(
                "<div class='cr-doll {}'>"
                "<img class='cr-doll-head{}' src='/ui/hud/combat_report/paperdoll_head.png'/>"
                "<img class='cr-doll-body{}' src='/ui/hud/combat_report/paperdoll_body.png'/>"
                "<img class='cr-doll-legs{}' src='/ui/hud/combat_report/paperdoll_legs.png'/>"
                "</div>",
                side_cls, off_cls(hits.head, " cr-doll-off"), off_cls(hits.body, " cr-doll-off"),
                off_cls(hits.legs, " cr-doll-off"));
        };
        const auto nums_rml = [&](const CombatHitBreakdown& hits) {
            return std::format(
                "<div class='cr-hit-nums'>"
                "<span class='{}'>{}</span>"
                "<span class='{}'>{}</span>"
                "<span class='{}'>{}</span>"
                "</div>",
                off_cls(hits.head, "cr-hit-off"), hits.head,
                off_cls(hits.body, "cr-hit-off"), hits.body,
                off_cls(hits.legs, "cr-hit-off"), hits.legs);
        };
        const auto side_cls = [](bool kill, double dmg) {
            if (kill) return " cr-side-kill";
            if (dmg > 0.0) return " cr-side-dmg";
            return " cr-side-empty";
        };
        const auto arrow_rml = [&](bool kill, double dmg) {
            if (!kill && dmg <= 0.0) return std::string();
            std::string out;
            if (has_arrow_fill)
                out += "<img class='cr-arrow-fill' src='/ui/hud/combat_report/arrow_fill.png'/>";
            if (has_arrow_outline)
                out += "<img class='cr-arrow-outline' src='/ui/hud/combat_report/arrow_outline.png'/>";
            return out;
        };
        const auto in_kill_tag = opp.is_killer ? "<span class='cr-kill-tag'>KILLED YOU</span>" : "";
        rows += std::format(
            "<div class='cr-row'>"
            "<div class='cr-side cr-side-out{}'>"
            "{}"
            "<div class='cr-bar-out'></div>"
            "<div class='cr-dmg-col'><div class='cr-dmg-out'>{}</div></div>"
            "<div class='cr-hits-group'>{}{}</div>"
            "</div>"
            "<div class='cr-center'>{}<div class='cr-opp-meta'>{}<span class='cr-opp-name'>{}</span></div></div>"
            "<div class='cr-side cr-side-in{}'>"
            "{}"
            "<div class='cr-hits-group'>{}{}</div>"
            "<div class='cr-dmg-col'><div class='cr-dmg-in'>{}</div>{}</div>"
            "<div class='cr-bar-in'></div>"
            "</div>"
            "</div>",
            side_cls(opp.eliminated, opp.damage_dealt),
            arrow_rml(opp.eliminated, opp.damage_dealt),
            std::lround(opp.damage_dealt),
            nums_rml(opp.hits_dealt),
            doll_rml("cr-doll-out", opp.hits_dealt),
            portrait_rml, weapon_rml, markup(opp.player_name),
            side_cls(opp.is_killer, opp.damage_taken),
            arrow_rml(opp.is_killer, opp.damage_taken),
            doll_rml("cr-doll-in", opp.hits_taken),
            nums_rml(opp.hits_taken),
            std::lround(opp.damage_taken), in_kill_tag);
    }
    set_text(document_, "cr-body", rows);
}

void PlayerScreens::update_duel_summary()
{
    const auto& summary = menus_.duel_summary_;
    if (!document_ || !summary) return;
    const bool in_party = !menus_.party_state.is_null();
    document_->GetElementById("summary-rematch")->SetProperty("display", in_party ? "block" : "none");
    set_text(document_, "summary-leave", in_party ? "Back to lobby" : "Back to menu");
    const auto ms = [](std::optional<double> value) {
        return value ? std::format("{:.0f} ms", *value) : std::string("-");
    };
    const auto percent = [](std::optional<double> value) {
        return value ? std::format("{:.0f}%", *value * 100) : std::string("-");
    };
    const auto yes_no = [](std::optional<bool> value) {
        if (!value) return std::string("-");
        return *value ? std::string("Yes") : std::string("No");
    };
    set_text(document_, "summary-score", std::format("{} - {}", summary->wins, summary->losses));
    set_text(document_, "summary-map",
             markup(summary->map.empty() ? "Duel" : menus_.map_name(summary->map)));
    set_text(document_, "summary-opponent", markup(summary->opponent));
    set_text(document_, "summary-scenes", std::format("{}", summary->scenes));
    set_text(document_, "summary-won", std::format("{}", summary->wins));
    set_text(document_, "summary-lost", std::format("{}", summary->losses));
    set_text(document_, "summary-skipped", std::format("{}", summary->skipped));
    const auto& own = summary->ownReaction;
    const auto& rival = summary->opponentReaction;
    set_text(document_, "summary-reaction-median", ms(own.medianMs));
    set_text(document_, "summary-reaction-opponent", ms(rival.medianMs));
    set_text(document_, "summary-reaction-gap",
             own.medianMs && rival.medianMs
                 ? std::format("{:.0f} ms {}", std::abs(*own.medianMs - *rival.medianMs),
                               *own.medianMs <= *rival.medianMs ? "faster" : "slower")
                 : std::string("-"));
    set_text(document_, "summary-ttk", ms(summary->timeToKillMs));
    set_text(document_, "summary-first-shot", percent(summary->firstShotAccuracy));
    set_text(document_, "summary-counter-strafe", percent(summary->counterStrafeRate));
    set_text(document_, "summary-damage-dealt", std::format("{:.0f}", summary->damageDealt / 100.0));
    set_text(document_, "summary-damage-taken", std::format("{:.0f}", summary->damageTaken / 100.0));
    set_text(document_, "summary-hits", std::format("{} / {} / {}", summary->hits[0],
                                                   summary->hits[1], summary->hits[2]));
    set_text(document_, "summary-win-rate",
             summary->scenes ? std::format("{:.0f}%", 100.0 * summary->wins / summary->scenes)
                             : std::string("-"));
    std::string rows;
    for (const auto& round : summary->rounds) {
        const auto result = round.skipped ? std::string("Skipped")
            : round.won ? std::string("Won")
            : round.outcome == av::sim::DuelOutcome::timeout ? std::string("Draw")
            : round.outcome == av::sim::DuelOutcome::trade ? std::string("Trade")
            : round.outcome == av::sim::DuelOutcome::abandoned ? std::string("Abandoned")
            : std::string("Lost");
        const auto result_class = round.won ? "es-green"
            : round.skipped || round.outcome == av::sim::DuelOutcome::timeout ? "es-muted"
            : "es-red-2";
        const auto scene = !round.sceneId.empty() ? markup(round.sceneId)
            : std::format("Scene {}", round.scene);
        rows += std::format(
            "<div class='summary-round-row es-line'><span>{}</span>"
            "<span class='{}'>{}</span><span>{}</span><span>{}</span>"
            "<span>{}</span><span>{}</span><span>{}</span></div>",
            scene, result_class, result,
            round.skipped ? std::string("-")
                : std::format("{:.0f}/{:.0f}", round.damageDealt / 100.0,
                              round.damageTaken / 100.0),
            round.skipped ? std::string("-") : ms(round.reactionMs),
            round.skipped ? std::string("-") : ms(round.timeToKillMs),
            round.skipped ? std::string("-") : yes_no(round.firstShotHit),
            round.skipped ? std::string("-") : yes_no(round.counterStrafe));
    }
    set_text(document_, "summary-rounds",
             rows.empty() ? "<div class='duel-panel-empty es-muted'>No scenes recorded</div>"
                          : rows);
}

void PlayerScreens::set_text(Rml::ElementDocument* doc, const char* id, const std::string& rml)
{
    if (!doc) {
        return;
    }
    if (auto* element = doc->GetElementById(id)) {
        set_text_if_changed(*element, rml);
    }
}

static bool labels_changed = false;

// Markup and screen code write many labels as plain English text. Chat keeps what people typed.
static void translate_labels(Rml::Element& element, const I18nCatalog& catalog)
{
    if (element.GetAttribute<Rml::String>("translate", {}) == "no" ||
        element.GetId().ends_with("chat-log") || element.GetId() == "home-chat-menu" ||
        element.GetId() == "home-chat-recipient") return;
    if (element.IsClassSet("es-icon-control")) {
        const auto label = element.GetAttribute<Rml::String>("aria-label", "");
        if (const auto* found = catalog.exact(label)) element.SetAttribute("aria-label", *found);
    }
    if (auto* text = rmlui_dynamic_cast<Rml::ElementText*>(&element)) {
        std::string key;
        std::istringstream words(text->GetText());
        for (std::string word; words >> word;) key += (key.empty() ? "" : " ") + word;
        if (const auto* found = catalog.exact(key)) text->SetText(*found);
        return;
    }
    for (int i = 0; i < element.GetNumChildren(); ++i) translate_labels(*element.GetChild(i), catalog);
}

void add_button_icons(Rml::Element& element)
{
    static const std::unordered_map<std::string_view, std::string_view> icons{
        {"servers", "list"}, {"welcome-servers", "list"}, {"online", "server"},
        {"panel-host", "server"}, {"panel-quick-host", "monitor"},
        {"home-bot-duel", "play"}, {"panel-solo", "bot"},
        {"home-join-code", "log-in"}, {"join-room", "log-in"}, {"dir-join", "log-in"}, {"panel-join", "log-in"},
        {"resume", "play"}, {"overlay-resume", "play"}, {"replay-open", "play"}, {"quick-start", "play"},
        {"retry", "rotate-ccw"}, {"summary-rematch", "rotate-ccw"}, {"finish", "flag"}, {"overlay-flag", "flag"},
        {"change-skin", "swords"}, {"overlay-collection", "swords"}, {"agent-picker", "user"},
        {"settings", "settings"}, {"overlay-settings", "settings"},
        {"practice-save", "bookmark"}, {"practice-save-found", "bookmark"}, {"practice-load", "map"},
        {"leave", "exit"}, {"overlay-leave", "exit"}, {"overlay-lobby", "exit"}, {"leave-party", "exit"},
        {"summary-leave", "exit"}, {"account-sign-out", "exit"}, {"quit", "exit"},
        {"overlay-spectate", "eye"}, {"overlay-skip", "skip-forward"}, {"overlay-end", "x"},
        {"overlay-pause", "pause"}, {"overlay-map", "map"}, {"host-map-open", "map"}, {"ready-party", "check"},
        {"copy-code", "copy"}, {"copy-invite", "copy"}, {"overlay-copy-practice", "copy"},
        {"xh-copy-code", "copy"}, {"xh-import-code", "download"},
        {"vi-choose", "upload"}, {"vi-detect", "search"},
        {"vi-clear", "trash"}, {"vi-undo", "undo-2"}, {"vi-apply", "check"},
        {"send-chat", "send"}, {"home-chat-send", "send"}, {"home-standings", "table-2"}, {"pl-new", "plus"},
    };
    if (element.GetTagName() != "button") {
        for (int i = 0; i < element.GetNumChildren(); ++i) add_button_icons(*element.GetChild(i));
        return;
    }
    auto name = element.GetAttribute<Rml::String>("icon", "");
    if (name.empty()) {
        const auto icon = icons.find(element.GetAttribute<Rml::String>("action", ""));
        if (icon == icons.end()) return;
        name = icon->second;
    }
    if (element.IsClassSet("es-icon-control") || element.IsClassSet("lab-nav-button") || !element.HasChildNodes() ||
        element.QuerySelector("svg") || element.QuerySelector("img") || element.QuerySelector("menu-clip")) return;
    auto image = element.GetOwnerDocument()->CreateElement("svg");
    image->SetClass("btn-icon", true);
    image->SetAttribute("src", "/ui/screens/chrome/" + name + ".svg");
    image->SetAttribute("aria-hidden", "true");
    element.InsertBefore(std::move(image), element.GetChild(0));
}

bool PlayerScreens::set_text_if_changed(Rml::Element& element, const std::string& rml)
{
    const auto* last_rml = element.GetAttribute("data-rendered-rml");
    if (last_rml && last_rml->GetType() == Rml::Variant::STRING &&
        last_rml->GetReference<Rml::String>() == rml) return false;
    element.SetInnerRML(rml);
    element.SetAttribute("data-rendered-rml", rml);
    labels_changed = true;
    return true;
}

PlayerScreens::PlayerScreens(Menus& menus, const av::D3D11Renderer& renderer)
    : menus_(menus), ui_(renderer.device(), renderer.context(), av::executable_folder() / "data"),
      data_(av::executable_folder() / "data"),
      i18n_(I18nCatalog::load(data_, menus.ui_prefs_.language)),
      catalog_(CollectionCatalog::load(data_))
{
    const auto capture = Menus::lobby_capture_view();
    home_active_ = capture.empty() || capture == "home";
    practice_active_ = capture == "practice";
    ensure_playlist_elements_registered();
    register_creator_detail_element();
    register_collection_preview_element();
}

static const std::string& title_build_version()
{
    static const auto version = running_build_version(av::executable_folder());
    return version;
}

// Style sheets are recolored as they load, so a theme change reloads the open document.
void PlayerScreens::install_menu_header()
{
    if ((screen_ == Screen::collection && (menus_.match_collection() || menus_.return_to_ == Screen::pause)) ||
        (screen_ == Screen::settings && (menus_.match_settings() || menus_.return_to_ == Screen::pause))) return;

    auto* bar = document_->QuerySelector(".tb");
    if (!bar && screen_ != Screen::creator && screen_ != Screen::online && screen_ != Screen::servers &&
        screen_ != Screen::duel_lobby && screen_ != Screen::results && screen_ != Screen::duel_summary) return;
    auto header = document_->CreateElement("div");
    header->SetId("lab-header");
    const auto tab = [&](std::string_view label, std::string_view action, bool selected) {
        return std::format("<button class='lab-nav-button{}' action='{}'><span id='{}-label'>{}</span></button>",
                           selected ? " on" : "", action, action, t(label));
    };
    const bool playlists = screen_ == Screen::drills &&
        (pending_playlist_tab_.value_or(lobby_picks_.map == "Playlists") ||
         Menus::lobby_capture_view() == "playlists" || Menus::lobby_capture_view() == "playlist-edit");
    const bool workshop = screen_ == Screen::creator && (open_workshop_from_header_ || workshop_open_ ||
        Menus::lobby_capture_view().starts_with("workshop"));
    header->SetInnerRML(
        "<div id='lab-brand' class='lab-brand' role='img' aria-label='AimVal'>AimVal</div>"
        "<div class='lab-nav' role='navigation'>" +
        tab("Home", "nav-home", screen_ == Screen::drills && home_active_) +
        tab("Drills", "nav-drills", screen_ == Screen::drills && !home_active_ && !practice_active_ && !playlists) +
        tab("Practice", "nav-practice", screen_ == Screen::drills && practice_active_) +
        tab("Playlists", "nav-playlists", playlists) +
        tab("Collection", "collection", screen_ == Screen::collection) +
        tab("Creator", "nav-creator-page", screen_ == Screen::creator && !workshop) +
        tab("Workshop", "nav-workshop", workshop) +
        tab("Calibration", "calibration", screen_ == Screen::calibration) +
        "</div><div id='lab-utility' class='lab-utility'>"
        "<button id='lab-kofi' class='lab-utility-button lab-kofi' action='" +
        std::string(kofi_action) +
        "'><span>Ko-fi</span></button>"
        "<button id='lab-profile' class='lab-utility-button' action='nav-profile' aria-label='Discord profile'>"
        "<svg class='lab-icon lab-account-icon' src='/ui/screens/chrome/account.svg'/><span id='lab-profile-label'>" +
        (menus_.account_signed_in() ? markup(menus_.account_profile_.effective_name()) : t("Discord sign in")) +
        "</span></button><button class='lab-utility-button lab-icon-button" +
        std::string(screen_ == Screen::settings ? " on" : "") +
        "' action='settings' aria-label='Settings'><svg class='lab-icon' src='/ui/screens/chrome/settings.svg'/></button>"
        "<button class='lab-utility-button lab-icon-button' action='quit' aria-label='Quit'>"
        "<svg class='lab-icon' src='/ui/screens/chrome/exit.svg'/></button></div>");
    auto* installed = document_->InsertBefore(std::move(header), document_->GetChild(0));
    const auto& version = title_build_version();
    apply_title_brand(ui_, installed->GetElementById("lab-brand"), version);
    installed->SetClass("has-build-version", !version.empty());
    document_->SetClass("lab-shell", true);
    if (bar) {
        bar->SetClass("lab-context", true);
        if (screen_ == Screen::drills) {
            auto* online = bar->GetElementById("nav-online");
            auto* tools = bar->QuerySelector(".tb-end");
            if (online && tools) {
                bar->InsertBefore(online->GetParentNode()->RemoveChild(online), tools);
                for (auto* control : {tools->GetElementById("ml-hours"), tools->QuerySelector(".tb-sens"),
                                      tools->GetElementById("nav-updates"), tools->GetElementById("btn-duels-drawer"),
                                      tools->GetElementById("quick-start")}) {
                    if (control) tools->AppendChild(tools->RemoveChild(control));
                }
            }
        }
        if (auto* profile = bar->QuerySelector(".profile-anchor")) {
            auto* utility = installed->GetElementById("lab-utility");
            auto* placeholder = utility->GetElementById("lab-profile");
            utility->InsertBefore(profile->GetParentNode()->RemoveChild(profile), placeholder);
            utility->RemoveChild(placeholder);
        }
    }

    install_menu_backdrop();
}

void PlayerScreens::install_menu_backdrop()
{
    const bool home = document_->GetElementById("home-screen") != nullptr;
    if (!home && !ui_.has_asset("ui/menu/lab-home-poster.jpg")) return;
    auto backdrop = document_->CreateElement("div");
    backdrop->SetClass("lab-backdrop", true);
    backdrop->SetAttribute("aria-hidden", "true");
    const auto motion = home
        ? "<menu-clip class='home-backdrop-clip' src='@installed-home-movie' continuous=''/>"
        : "";
    backdrop->SetInnerRML(std::format("<div id='lab-backdrop-art' class='lab-backdrop-art'/>{}"
                                      "<div class='lab-backdrop-shade'/>", motion));
    document_->InsertBefore(std::move(backdrop), document_->GetChild(0));
}

void PlayerScreens::update_pause_map_art(Rml::Element& element, const std::string& map)
{
    if (element.GetAttribute<Rml::String>("art-map", {}) == map) return;
    element.SetAttribute("art-map", map);
    const auto key = "ui/menu/maps/" + map + "-large.jpg";
    auto asset = ui_.has_asset(key) ? "/" + key : cover(map);
    if (asset.empty() && element.IsClassSet("home-shelf-photo")) asset = "/ui/menu/home/cover-training.png";
    element.SetClass("has-art", !asset.empty());
    if (element.GetTagName() == "menu-clip") {
        element.SetAttribute("still", asset);
        return;
    }
    if (asset.empty()) element.RemoveProperty("decorator");
    else element.SetProperty("decorator", std::format("image({} cover)", asset));
}

void PlayerScreens::apply_theme()
{
    bool dark = true;
    if (menus_.ui_prefs_.theme == "System") {
#ifdef _WIN32
        DWORD light{}, size = sizeof(light);
        dark = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                            L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) != ERROR_SUCCESS || !light;
#else
        dark = SDL_GetSystemTheme() != SDL_SYSTEM_THEME_LIGHT;
#endif
    }
    const Theme& theme = resolve_theme(menus_.ui_prefs_.theme, dark);
    if (theme_ == &theme) {
        return;
    }
    theme_ = &theme;
    creator_place_loaded_.clear();
    set_tool_icon_theme(theme.accent, theme.text);
    ui_.set_asset_filter([&theme](std::string_view name, std::string content) {
        return themed_asset(name, std::move(content), theme);
    });
    // Prime the themed stylesheet before a player opens Collection over a match.
    if (auto* collection = ui_.context().LoadDocument(document_name(Screen::collection))) collection->Close();
    if (document_) {
        if (auto* body = document_->GetElementById("st-body")) {
            pending_scroll_ = body->GetScrollTop();
        }
        document_->RemoveEventListener("blur", this, true);
        document_->Close();
        document_ = nullptr;
        // Unload now so the logo is not served from the closing document's cache.
        ui_.context().Update();
    }
}

void PlayerScreens::reload_locale()
{
    i18n_ = I18nCatalog::load(data_, menus_.ui_prefs_.language);
    update_ = true;
}

std::string PlayerScreens::creator_place() const
{
    return creator_.value("place", std::string("range"));
}

const av::workshop::WorkshopSession& PlayerScreens::buddy_session() const
{
    static const av::workshop::WorkshopSession guest;
    if (!workshop_session_ || workshop_session_->token.empty() || workshop_identity_.valid() || workshop_identity_stale_)
        return guest;
    return *workshop_session_;
}

std::string PlayerScreens::equipped_buddy(std::string_view weapon) const
{
    return av::workshop::equipped_buddy(buddy_session(), menus_.ui_prefs_.buddy_selections, weapon);
}

std::string PlayerScreens::tr(std::string_view text) const
{
    return i18n_.translate(text);
}

std::string PlayerScreens::t(std::string_view text) const
{
    return markup(tr(text));
}

std::string PlayerScreens::cover(const std::string& id) const
{
    if (id.empty()) {
        return {};
    }
    const auto key = "aim-maps/" + id + ".cover.webp";
    return ui_.has_asset(key) ? "/" + key : std::string{};
}

bool PlayerScreens::matches(const Drill& drill) const
{
    return (menus_.map_ == 0 || drill.map == menus_.maps_[menus_.map_]) &&
           (menus_.type_ == 0 || drill.type == type_ids[menus_.type_]) &&
           (!menus_.only_favorites_ ||
            std::ranges::find(menus_.settings_.favorites, drill.id) !=
                menus_.settings_.favorites.end());
}

void PlayerScreens::ensure_selection_matches()
{
    if (menus_.drills_.empty()) {
        return;
    }
    if (menus_.selected_ < menus_.drills_.size() && matches(menus_.selected())) {
        return;
    }
    if (const auto first = std::ranges::find_if(menus_.drills_,
            [this](const Drill& drill) { return matches(drill); });
        first != menus_.drills_.end()) {
        menus_.selected_ = size_t(first - menus_.drills_.begin());
    }
}

void PlayerScreens::apply_translations()
{
    if (!document_) {
        return;
    }
    const auto translate_id = [&](const char* id, std::string_view fallback) {
        auto* element = document_->GetElementById(id);
        if (element && element->IsClassSet("es-icon-control"))
            element->SetAttribute("aria-label", t(fallback));
        else
            set_text(document_, id, t(fallback));
    };
    for (const auto& [id, label] : {std::pair{"nav-lobby-l", "VALORANT Training"},
             std::pair{"nav-creator-l", "Creator"}, std::pair{"nav-online-l", "Online"},
             std::pair{"nav-collection-l", "Collection"},
             std::pair{"nav-calibration-l", "Calibration"},
             std::pair{"nav-settings-l", "Settings"}, std::pair{"nav-home-label", "Home"},
             std::pair{"nav-drills-label", "Drills"},
             std::pair{"nav-practice-label", "Practice"},
             std::pair{"nav-playlists-label", "Playlists"}, std::pair{"collection-label", "Collection"},
             std::pair{"nav-creator-page-label", "Creator"}, std::pair{"nav-workshop-label", "Workshop"},
             std::pair{"calibration-label", "Calibration"}}) {
        translate_id(id, label);
    }
    if (auto* kofi = document_->GetElementById("lab-kofi")) {
        kofi->SetAttribute("aria-label", t("Support me on Ko-fi"));
    }
    if (!menus_.account_signed_in()) {
        translate_id("lab-profile-label", "Discord sign in");
    }
    if (screen_ == Screen::drills) {
        translate_id("quick-start", "Quick start");
        translate_id("nav-quit", "Quit");
    } else if (screen_ == Screen::pause) {
        translate_id("pause-title", "Paused");
        translate_id("btn-resume", "Resume");
        translate_id("btn-change-skin", "Collection");
        translate_id("btn-retry", "Restart");
        translate_id("btn-agent", "Pick your agent");
        translate_id("btn-settings", "Settings");
        translate_id("btn-finish", "End round");
        translate_id("btn-leave", "Back to lobby");
    } else if (screen_ == Screen::results) {
        translate_id("lbl-score", "Score");
        translate_id("lbl-time", "Time");
        translate_id("lbl-hit-rate", "Hit rate");
        translate_id("lbl-kills", "Kills");
        translate_id("lbl-records", "Rank records");
        translate_id("lbl-more-drills", "More on this map");
        translate_id("btn-retry", "Play again");
        translate_id("btn-leave", "Drills");
    } else if (screen_ == Screen::match_overlay) {
        translate_id("match-overlay-title", "Match");
        translate_id("btn-overlay-resume", "Resume");
        translate_id("btn-overlay-settings", "Settings");
        translate_id("btn-overlay-collection", "Collection");
        translate_id("btn-overlay-leave", "Leave");
    } else if (screen_ == Screen::buy_menu) {
    } else if (screen_ == Screen::settings) {
        translate_id("settings-title", "Settings");
        translate_id("nav-back", "Back");
    } else if (screen_ == Screen::collection) {
        translate_id("nav-quit", "Quit");
        if (menus_.match_collection() || menus_.return_to_ == Screen::pause)
            translate_id("nav-lobby-l", "Back");
    } else if (screen_ == Screen::agent_picker || screen_ == Screen::server_agent_picker) {
        translate_id("ap-title", "Pick your agent");
        translate_id("ap-close", "Back");
        translate_id("ap-confirm", screen_ == Screen::server_agent_picker && !menus_.match_agent_picker_open()
            ? "Join server" : "Select agent");
    }
}

void PlayerScreens::update_online()
{
    auto* map_select = static_cast<Rml::ElementFormControlSelect*>(document_->GetElementById("room-map"));
    if (map_select->GetNumOptions() != 0) return;
    std::string ranks, weapons = "<option value='any'>Default (Vandal)</option>";
    map_select->Add("Random", "random");
    for (const auto& map : menus_.maps_) {
        if (av::net::map_assets(map)) {
            const auto index = map_select->Add(markup(menus_.map_name(map)), map);
            if (auto* option = map_select->GetOption(index)) update_pause_map_art(*option, map);
        }
    }
    for (const auto index : duel_bot_display_order) {
        const auto rank = duel_bot_ids[index];
        ranks += std::format("<option value='{}'>{}</option>", rank, duel_bot_label(rank));
    }
    map_select->SetValue(menus_.settings_.duel_map);
    if (map_select->GetValue().empty()) map_select->SetSelection(0);
    update_pause_map_art(*document_->GetElementById("room-map-photo"), map_select->GetValue());
    set_text(document_, "room-rank", ranks);
    for (const auto& [tier, list] : menus_.duel_weapon_tiers_) {
        for (const auto& weapon : list)
            weapons += std::format("<option value='{}'>{}</option>", markup(weapon), markup(title_case(weapon)));
        weapons += std::format("<option value='random-{}'>Random from {}</option>", markup(tier), markup(tier));
    }
    set_text(document_, "room-weapon", weapons);
    static_cast<Rml::ElementFormControl*>(document_->GetElementById("room-weapon"))
        ->SetValue(menus_.settings_.duel_weapon);
    static_cast<Rml::ElementFormControl*>(document_->GetElementById("room-rank"))
        ->SetValue(std::string(duel_bot_ids.at(menus_.settings_.duel_bot_rank)));
}

void PlayerScreens::update_host_controls()
{
    const auto value = [&](const char* id) {
        return static_cast<Rml::ElementFormControl*>(document_->GetElementById(id))->GetValue();
    };
    const auto route = host_room_route(value("room-mode"), value("room-format"),
        menus_.settings_.duel_friend_server == 1, menus_.settings_.duel_bot_server == 0);
    const bool solo = route == HostRoomRoute::solo_local || route == HostRoomRoute::solo_official;
    const bool deathmatch = route == HostRoomRoute::deathmatch;
    const bool quick = route == HostRoomRoute::quick_host;
    const bool pc = quick || route == HostRoomRoute::solo_local;
    auto* pc_button = document_->GetElementById("room-pc");
    pc_button->SetAttribute("aria-pressed", pc ? "true" : "false");
    document_->GetElementById("room-nae")->SetAttribute("aria-pressed", pc ? "false" : "true");
    const bool open_duels = route == HostRoomRoute::open_duels;
    const bool signed_in = menus_.account_signed_in();
    const auto visible = [&](const char* id, bool show) {
        document_->GetElementById(id)->SetClass("hidden", !show);
    };
    visible("room-format-field", open_duels || route == HostRoomRoute::duel_lobby);
    visible("room-visibility-field", quick && signed_in && menus_.quick_host_public_ok());
    visible("room-capacity-field", quick && menus_.quick_host_arena_ok());
    visible("room-rank-field", solo);
    visible("room-weapon-field", !deathmatch && !open_duels);
    auto* button = document_->GetElementById("room-host");
    button->SetAttribute("icon", solo ? "bot" : "server");
    const bool sign_in = !solo && !signed_in && (!pc || !menus_.quick_host_guest_ok());
    set_text_if_changed(*button, sign_in && (!quick || menus_.quick_host_enabled()) ? "Sign in to host" :
        solo ? "Play vs bot" : deathmatch ? "Host Deathmatch" : quick ? "Host on this PC" :
        open_duels ? "Host open server" : "Host 1v1 lobby");
    const bool unavailable = quick && !menus_.quick_host_enabled();
    const bool online_busy = menus_.connecting || menus_.party_busy || !menus_.party_command.is_null();
    const bool busy = menus_.quick_host_active() || online_busy;
    if (unavailable || busy) button->SetAttribute("disabled", "");
    else button->RemoveAttribute("disabled");
    for (const auto* id : {"room-nae", "room-pc", "room-mode", "room-map", "room-format",
                          "room-visibility", "room-capacity", "room-rank", "room-weapon"}) {
        auto* field = document_->GetElementById(id);
        const bool location = field == pc_button || field->GetId() == "room-nae";
        const bool disabled = (location ? online_busy : busy) || (deathmatch && field == pc_button);
        if (disabled != field->HasAttribute("disabled")) {
            if (disabled) field->SetAttribute("disabled", "");
            else field->RemoveAttribute("disabled");
        }
    }
    set_text_if_changed(*document_->GetElementById("room-host-status"),
        unavailable ? "Hosting on this PC is unavailable. Choose Official (NAE) or try again." :
        menus_.account_.signing_in() ? "Waiting for Discord sign-in..." :
        !menus_.account_.message.empty() ? markup(menus_.account_.message) :
        quick && menus_.duel_quick_relay_only_ ? "Friends connect through a relay that hides your IP." : "");
    const bool joining = menus_.quick_host && menus_.quick_host->role() == QuickHostSession::Role::guest;
    update_quick_status("room-quick-status", quick && !joining);
    update_quick_status("room-join-status", joining);
    auto* join = document_->GetElementById("room-join-submit");
    if (busy && !join->HasAttribute("disabled")) join->SetAttribute("disabled", "");
    else if (!busy) join->RemoveAttribute("disabled");
}

void PlayerScreens::host_online_room()
{
    if (menus_.connecting || menus_.party_busy || !menus_.party_command.is_null() || menus_.quick_host_active()) return;
    room_join_feedback_ = false;
    menus_.error({});
    const auto value = [&](const char* id) {
        return static_cast<Rml::ElementFormControl*>(document_->GetElementById(id))->GetValue();
    };
    auto& settings = menus_.settings_;
    const auto route = host_room_route(value("room-mode"), value("room-format"),
        settings.duel_friend_server == 1, settings.duel_bot_server == 0);
    const bool solo = route == HostRoomRoute::solo_local || route == HostRoomRoute::solo_official;
    const bool deathmatch = route == HostRoomRoute::deathmatch;
    const bool quick = route == HostRoomRoute::quick_host;
    if (!solo && !menus_.account_signed_in() && (!quick || !menus_.quick_host_guest_ok())) {
        menus_.account_action("account-sign-in");
        return;
    }
    const bool lobby = route == HostRoomRoute::duel_lobby;
    const auto map = value("room-map");
    const auto weapon = value("room-weapon");
    RoomRequest request{{}, map, deathmatch ? "deathmatch" :
        solo || lobby || quick ? "duels" : "duelpool",
        solo ? value("room-rank") : std::string{}, solo || lobby || quick ? weapon : std::string{}};
    const auto rank = std::ranges::find(duel_bot_ids, request.bot);
    menus_.resolve_room_loadout(request);
    if (!av::net::map_assets(request.map) || (solo && rank == duel_bot_ids.end())) {
        menus_.error("Select a supported map and opponent.");
        return;
    }
    settings.duel_map = map;
    if (solo || lobby || quick) settings.duel_weapon = weapon;
    if (solo) settings.duel_bot_rank = static_cast<int>(rank - duel_bot_ids.begin());
    menus_.save();
    if (quick) {
        const bool public_room = menus_.account_signed_in() && menus_.quick_host_public_ok() &&
            value("room-visibility") == "public";
        const auto* capacity = static_cast<Rml::ElementFormControlInput*>(document_->GetElementById("room-capacity"));
        menus_.start_quick_host(std::move(request), public_room,
            static_cast<std::size_t>(std::clamp(std::stoi(capacity->GetValue()), 2, 8)));
        return;
    }
    request.local = route == HostRoomRoute::solo_local;
    if (request.local && request.weapon == "any") request.weapon = "vandal";
    menus_.room_request = std::move(request);
    if (lobby) menus_.duel_lobby_action("host");
    else action_ = MenuAction::connect;
}

void PlayerScreens::draw_online_hud(const av::D3D11Renderer& renderer, const std::string& status)
{
    if (room_status_ != status) {
        room_status_ = status;
        update_ = true;
    }
    (void)draw(renderer, Screen::online_hud, false, fov_, reflex_available_);
}

bool PlayerScreens::has_asset(std::string_view virtual_path) const
{
    if (virtual_path.empty()) {
        return false;
    }
    return ui_.has_asset(virtual_path);
}

// Full-screen map intro. The image motion is decorative, while the current
// text/phase comes from actual load events. The plan worker owns only copies.
void PlayerScreens::update_loading()
{
    const bool room = screen_ == Screen::connecting;
    const bool changing = !room && !menus_.connecting_map.empty();
    const bool authored = !room && !changing;
    const auto selection = authored ? menus_.loading_drill : std::nullopt;
    const auto selected = authored ? std::make_optional(selection ? selection->drill : menus_.selected()) : std::nullopt;
    const auto map = !menus_.connecting_map.empty() ? menus_.connecting_map
        : room ? menus_.room_request.map : selected ? selected->map : std::string{};
    const auto map_label = map.empty() ? std::string{} : t(menus_.map_name(map));
    set_text(document_, "loading-map-title", map_label.empty()
        ? t(room ? "Duel" : "Training") : map_label);
    set_text(document_, "loading-mode", t(room ? "ONLINE MATCH" : changing ? "MAP CHANGE" : "TRAINING DRILL"));
    set_text(document_, "drill-name", selected ? markup(selected->name) : "");
    const auto show = [&](const char* id, bool visible) {
        if (auto* element = document_->GetElementById(id)) {
            if (visible) element->RemoveProperty("display");
            else element->SetProperty("display", "none");
        }
    };
    show("drill-name", selected.has_value());

    const std::string special = room ? "duel"
        : map.starts_with("aimrush") ? "aimrush" : map == "fastreflex" ? "fastaim" : "";
    const auto photo = "ui/menu/maps/" + map + "-large.jpg";
    std::string image = map.empty() || !has_asset(photo) ? std::string{} : "/" + photo;
    if (image.empty() && !special.empty()) {
        const auto key = "local/loading/maps/" + special
            + (room ? ".loading.webp" : ".cover.webp");
        if (has_asset(key)) image = "/" + key;
    }
    if (image.empty()) image = cover(map);
    if (auto* art = document_->GetElementById("cover")) {
        if (image.empty()) art->RemoveAttribute("still");
        else if (art->GetAttribute<Rml::String>("still", {}) != image)
            art->SetAttribute("still", image);
    }
    show("cover", !image.empty());
    show("cover-fallback", image.empty());
    if (image.empty()) set_text(document_, "cover-fallback", map_label);

    // Generate themed art off the presentation thread. When projection is
    // unavailable, return a plain themed image rather than flashing the raw HUD map.
    const auto key = std::format("{}|{}|{}|{}|{}", loading_plan_serial_, menus_.loading_drill_serial, map,
        selected ? selected->id : std::string{}, theme_ ? theme_->name : "");
    if (key != loading_plan_key_) {
        loading_plan_key_ = key;
        loading_plan_art_.clear();
        loading_plan_bots_ = 0;
        loading_plan_starts_ = 0;
    }
    if (theme_ && !loading_plan_future_.valid() && loading_plan_attempted_ != key) {
        loading_plan_attempted_ = key;
        try {
            const auto data = data_;
            const auto cache = lobby_cache_dir();
            const auto theme = *theme_;
            // Replay and recording can use an in-memory scenario rather than
            // the selected file. Show plain map art instead of guessing marks.
            loading_plan_future_ = std::async(std::launch::async,
                [data, cache, theme, key, map, selection]() -> LoadingPlanResult {
                    try {
                        av::sim::DrillPlan plan;
                        if (!map.empty()) plan.map = map;
                        if (selection && selection->authored_preview) {
                            try {
                                DrillLaunchOptions launch;
                                launch.start_weapon = selection->start_weapon;
                                launch.tweaks = selection->tweaks;
                                launch.aim_rush = selection->aim_rush;
                                plan = build_loading_drill_plan(data.parent_path(), selection->drill, launch);
                            } catch (...) {
                                // Actual loader reports the error; an optional
                                // preview must not replace it or the plain map.
                            }
                        }
                        const auto bots = static_cast<unsigned>(std::ranges::count_if(plan.bots,
                            [](const auto& group) { return !group.empty(); }));
                        const auto starts = static_cast<unsigned>(plan.starts.size());
                        if (!plan.map && !bots && !starts && plan.floor.empty() && plan.boxes.empty())
                            return {key, {}, 0, 0};
                        const auto art = ensure_drill_plan_png(cache, data, plan,
                            selection ? selection->drill.id : map, true, theme, true);
                        if (!art.empty()) return {key, art, bots, starts};
                        return {key, ensure_loading_map_fallback_png(data, map, theme), 0, 0};
                    } catch (...) { return {key, {}, 0, 0}; }
                });
        } catch (...) {
            // No optional worker allocation or path error may disable Rml.
        }
    }
    const bool generated = !loading_plan_art_.empty() && has_asset(loading_plan_art_);
    const auto plan = generated ? loading_plan_art_ : std::string{};
    if (auto* minimap = document_->GetElementById("minimap"); minimap && !plan.empty() &&
        minimap->GetAttribute<Rml::String>("data-plan", {}) != plan) {
        minimap->SetProperty("decorator", std::format("image(/{} contain)", plan));
        minimap->SetAttribute("data-plan", plan);
    }
    show("minimap", !plan.empty());

    const std::vector<std::string_view> steps = room
        ? std::vector<std::string_view>{"Connecting to room", "Loading map", "Waiting for players"}
        : changing ? std::vector<std::string_view>{"Loading map", "Entering"}
        : std::vector<std::string_view>{"Loading map", "Preparing drill", "Entering"};
    const int count = static_cast<int>(steps.size());
    const int step = std::clamp(menus_.loading_step, 0, count - 1);
    const bool ready = menus_.loading_fill >= 1.f;
    set_text(document_, "loading-status", ready ? t("Ready") : t(steps[step]));
    std::string list;
    for (int i = 0; i < count; ++i) {
        list += std::format("<div class='loading-step {}'><span class='loading-step-dot'></span><span>{}</span></div>",
            ready || i < step ? "is-complete" : i == step ? "is-current" : "", t(steps[i]));
    }
    set_text(document_, "loading-steps", list);
}

void PlayerScreens::tick_loading_motion()
{
    if (loading_plan_future_.valid() &&
        loading_plan_future_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            auto result = loading_plan_future_.get();
            if (result.key == loading_plan_key_) {
                loading_plan_art_ = std::move(result.art);
                loading_plan_bots_ = result.bots;
                loading_plan_starts_ = result.starts;
            }
        } catch (...) {
            // Future startup or execution failures leave the plain fallback.
        }
        // Update only on completion. A stale worker result can never replace
        // the current destination; update_loading queues its request instead.
        update_loading();
    }
    const bool motion = !ui_reduced_motion() &&
        menus_.settings_.interface_mode != InterfaceMode::performance;
    const auto now = std::chrono::steady_clock::now();
    if (!loading_motion_started_ || loading_plan_key_ != loading_destination_) {
        loading_motion_started_ = true;
        loading_destination_ = loading_plan_key_;
        loading_started_at_ = now;
    }
    const float elapsed = std::chrono::duration<float>(now - loading_started_at_).count();
    if (auto* cover = document_->GetElementById("cover"))
        cover->SetAttribute("crop-zoom", loading::cinematic_zoom(elapsed, motion));
    if (auto* pulse = document_->GetElementById("loading-pulse"))
        pulse->SetProperty("opacity", std::format("{:.3f}", loading::status_pulse(elapsed, motion)));
}

void PlayerScreens::update_duel_lobby()
{
    const auto& lobby = menus_.party_state;
    if (lobby.is_null()) return;
    const auto map = lobby.at("map").get<std::string>();
    update_pause_map_art(*document_->GetElementById("duel-map-photo"), map);
    if (auto* backdrop = document_->GetElementById("lab-backdrop-art")) update_pause_map_art(*backdrop, map);
    set_text(document_, "duel-map-label", std::format(
        "<strong>{}</strong><span>{}</span>",
        markup(lobby.at("mapName").get<std::string>()),
        markup(title_case(lobby.at("weapon").get<std::string>()))));
    set_text(document_, "match-code", markup(lobby.at("code").get<std::string>()));
    const auto& players = lobby.at("players");
    const bool host = lobby.value("host", false);
    const auto& bot = lobby.at("bot");
    const bool abilities = lobby.value("abilities", false);
    const auto show_seconds = [&](const char* key, std::string_view fallback) {
        const auto& seconds = lobby.at(key);
        return seconds.is_null() ? std::string(fallback) : seconds.dump();
    };
    auto* settings = document_->GetElementById("duel-settings");
    const auto revision = lobby.at("revision").get<int>();
    if (settings && settings->GetAttribute<int>("revision", -1) != revision) {
        settings->SetAttribute("revision", revision);
        const int scenes = lobby.at("scenes").get<int>();
        if (host) {
            constexpr std::string_view scene_default = "Scene default";
            const auto option = [](std::string_view id, std::string_view label, bool selected) {
                return std::format("<option value='{}'{}>{}</option>", markup(id),
                    selected ? " selected='selected'" : "", markup(label));
            };
            const auto field = [](std::string_view id, std::string_view title, std::string content) {
                return std::format("<div class='duel-settings-field'><label for='{}'>{}</label>{}</div>",
                    id, title, content);
            };
            const auto select = [&](std::string_view id, std::string_view title, std::string options) {
                return field(id, title, std::format("<select class='es-control' id='{}'>{}</select>",
                    id, options));
            };
            auto maps = option("random", "Random", map == "random");
            for (const auto id : av::sim::upstream_map_ids()) {
                maps += option(id, menus_.map_name(std::string(id)), map == id);
            }
            const auto weapon = lobby.at("weapon").get<std::string>();
            std::string weapons = option("any", "Any", weapon == "any");
            std::string counts;
            for (const auto& [tier, list] : menus_.duel_weapon_tiers_) {
                for (const auto& id : list) weapons += option(id, title_case(id), weapon == id);
                weapons += option("random-" + tier, "Random from " + tier, weapon == "random-" + tier);
            }
            for (const int count : {0, 50, 100, 200}) {
                const auto id = std::to_string(count);
                counts += option(id, count ? id : "Unlimited", count == scenes);
            }
            const auto timing = [&](const char* id, const char* title, const char* key) {
                return field(id, title, std::format(
                    "<div class='duel-timing-input'>"
                    "<input class='es-input' id='{}' type='text' maxlength='12' "
                    "placeholder='{}' value='{}'/>"
                    "<span class='duel-timing-placeholder es-muted' aria-hidden='true'>{}</span></div>",
                    id, scene_default, show_seconds(key, ""), scene_default));
            };
            auto controls = select("party-map", "Map", std::move(maps)) +
                select("party-weapon", "Weapon", std::move(weapons)) +
                select("party-scenes", "Scenes", std::move(counts));
            if (players.size() == 1) {
                auto ranks = option("", "Off", bot.is_null());
                for (const auto index : duel_bot_display_order) {
                    const auto id = duel_bot_ids[index];
                    ranks += option(id, std::string(duel_bot_label(id)),
                        !bot.is_null() && bot.get_ref<const std::string&>() == id);
                }
                controls += select("party-bot", "Solo opponent", std::move(ranks));
            }
            controls += field("party-abilities", "Abilities", std::format(
                "<button id='party-abilities' action='party-abilities' aria-pressed='{}' class='es-control'>{}</button>",
                abilities ? "true" : "false", abilities ? "On" : "Off"));
            controls += timing("party-freeze", "Freeze (s)", "freezeSeconds") +
                        timing("party-limit", "Time limit (s)", "timeLimitSeconds");
            controls += "<div class='duel-actions duel-timing-actions'><button action='party-timing' "
                        "class='es-control'>Apply timing</button>";
            if (players.size() == 2)
                controls += "<button action='party-kick' class='es-control'>Kick guest</button>";
            settings->SetInnerRML("<div class='duel-settings'>" + controls + "</div></div>");
        } else {
            settings->SetInnerRML(std::format(
                "<div class='duel-settings-summary es-soft'><div>Scenes: {}</div>"
                "<div>Freeze (s): {}</div><div>Time limit (s): {}</div><div>Abilities: {}</div></div>",
                scenes ? std::to_string(scenes) : "Unlimited",
                show_seconds("freezeSeconds", "Scene default"),
                show_seconds("timeLimitSeconds", "Scene default"), abilities ? "On" : "Off"));
        }
    }
    set_text(document_, "duel-count", std::format("{}/2 players", players.size()));
    std::string roster;
    bool ready = false;
    int own_color = std::clamp(menus_.settings_.duel_color, 0, 7);
    std::string own_agent(normalize_duel_agent(menus_.settings_.duel_agent));
    // KAY/O baked in each Vulcan color (tools/ui/bake-kayo-colors.py); a plain swatch when missing.
    const bool kayo_colors = has_asset("/ui/kayo_colors/kayo_0.png");
    const auto agent_icon = [&](std::string_view agent_id, int color_index, const char* image_class) {
        if (agent_id == "hush" && !has_asset("/ui/hud/portraits/hush.png")) return std::string("Hush");
        return duel_agent_portrait_markup(agent_id, color_index, image_class, kayo_colors);
    };
    for (const auto& player : players) {
        const bool you = player.at("you") == true;
        const bool member_ready = player.at("ready") == true;
        const int seat_color = std::clamp(player.value("color", 0), 0, 7);
        const std::string seat_agent(normalize_duel_agent(player.value("agent", std::string{"vulcan"})));
        if (you) {
            ready = member_ready;
            own_color = seat_color;
            own_agent = seat_agent;
        }
        roster += std::format(
            "<div class='duel-seat es-raised'><span class='duel-seat-name'>"
            "{}<span class='duel-seat-label'>{}{}</span></span>"
            "<span class='duel-seat-state {}'>{}</span></div>",
            agent_icon(seat_agent, seat_color, "duel-seat-kayo"),
            markup(player.at("name").get<std::string>()), you ? " (you)" : "",
            member_ready ? "es-green" : "es-muted", member_ready ? "Ready" : "Not ready");
    }
    if (!bot.is_null()) {
        roster += std::format("<div class='duel-seat es-raised'>{} bot</div>",
            markup(std::string(duel_bot_label(bot.get<std::string>()))));
    } else if (players.size() == 1) {
        roster += "<div class='duel-seat es-stage es-muted'>Open slot</div>";
    }
    set_text(document_, "duel-roster", roster);
    set_text(document_, "duel-agent-name", std::string(duel_agent_display_name(own_agent)));
    if (auto* swatch = document_->GetElementById("duel-vulcan-swatch")) {
        swatch->SetProperty("background-color", duel_color_hexes[own_color]);
    }
    if (auto* color_select = dynamic_cast<Rml::ElementFormControlSelect*>(
            document_->GetElementById("duel-vulcan-color"))) {
        // RmlUi sends Change for every SetValue. Only a pick by the player may choose Vulcan.
        updating_vulcan_color_ = true;
        color_select->SetValue(std::to_string(own_color));
        updating_vulcan_color_ = false;
    }
    std::string agents_markup;
    for (const auto& agent : duel_agents) {
        const std::string icon = agent_icon(agent.id, own_color, "duel-agent-img");
        const bool selected = own_agent == agent.id;
        const bool disabled = abilities && av::sim::agent_from_string(agent.id) == av::sim::AgentId::none;
        agents_markup += std::format(
            "<button action='duel-agent' field='{}' title='{}' class='es-control duel-agent-btn {}'{}>{}</button>",
            agent.id, markup(agent.name), selected ? "es-red-wash" : "",
            disabled ? " disabled='disabled'" : "", icon);
    }
    set_text(document_, "duel-agents", agents_markup);
    set_text(document_, "party-ready", ready ? "Unready" : "Ready");
    // The newest lines that fit the log; each name keeps its seat color.
    const auto& chat = menus_.duel_chat;
    if (auto* section = document_->GetElementById("duel-chat")) {
        section->SetProperty("display", chat.supported() ? "flex" : "none");
    }
    constexpr std::size_t visible_chat_lines = 6;
    std::string chat_markup;
    const auto first_line = chat.lines().size() > visible_chat_lines
        ? chat.lines().size() - visible_chat_lines : std::size_t{0};
    for (std::size_t i = first_line; i < chat.lines().size(); ++i) {
        const auto& line = chat.lines()[i];
        chat_markup += std::format(
            "<div class='duel-chat-line'><span class='duel-chat-name' style='color: {};'>{}</span>"
            "<span class='es-soft'> {}</span></div>",
            duel_color_hexes[std::clamp(line.color, 0, 7)], markup(line.name), markup(line.text));
    }
    if (chat_markup.empty()) chat_markup = "<div class='duel-chat-line es-muted'>No messages yet</div>";
    set_text(document_, "duel-chat-log", chat_markup);
}

void PlayerScreens::send_lobby_chat()
{
    auto* field = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("duel-chat-input"));
    if (field && menus_.duel_lobby_chat(field->GetValue())) field->SetValue("");
}

void PlayerScreens::directory_action(const std::string& action, int index)
{
    using Page = DuelAccount::Page;
    using nlohmann::json;
    auto& a = menus_.account_;
    update_ = true;
    if (action == "dir-back") return menus_.server_back();
    if (action == "dir-my-place") {
        auto* list = document_->GetElementById("server-list");
        if (auto* row = list->QuerySelector(".standing-self")) {
            row->ScrollIntoView({Rml::ScrollAlignment::Nearest, Rml::ScrollAlignment::Nearest,
                                 Rml::ScrollBehavior::Instant, Rml::ScrollParentage::Closest});
            if (auto* profile = row->QuerySelector("button")) profile->Focus();
        }
        return;
    }
    if (a.page == Page::standings && action.starts_with("dir-board-sort-")) {
        const auto key = action.substr(15);
        if (key != "place" && key != "name" && key != "wins" && key != "losses" && key != "draws" &&
            key != "kills" && key != "deaths" && key != "headshots") return;
        standings_descending_ = standings_sort_ == key ? !standings_descending_ : key != "place" && key != "name";
        standings_sort_ = key;
        return;
    }
    if (action == "dir-cancel") return menus_.cancel_login();
    if (action == "dir-join") {
        const auto* field = static_cast<Rml::ElementFormControl*>(document_->GetElementById("directory-code"));
        join_browser_room(field->GetValue());
        return;
    }
    if (action == "dir-map") {
        std::set<std::string> maps;
        for (const auto& row : menus_.servers) maps.insert(row.at("map").get<std::string>());
        const auto next = maps.upper_bound(menus_.server_map_);
        menus_.server_map_ = next == maps.end() ? "" : *next;
    } else if (action == "dir-abilities") {
        menus_.server_abilities_ = (menus_.server_abilities_ + 1) % 3;
    } else if (action == "dir-open") {
        menus_.server_open_ = !menus_.server_open_;
    } else if (action.starts_with("dir-sort-")) {
        const auto key = action.substr(9);
        if (key != "name" && key != "map" && key != "count" && key != "ping") return;
        // The fullest servers come first, the nearest ones too.
        menus_.server_descending_ = menus_.server_sort_ == key ? !menus_.server_descending_ : key == "count";
        menus_.server_sort_ = key;
        update_duel_panel_ = true;
    } else if (action == "dir-refresh" && a.page == Page::servers) {
        menus_.error({});
        menus_.refresh_duel_panel();
    } else if (a.request.valid() || a.signing_in()) {
        return;
    } else if (action == "dir-login") {
        menus_.account_request({{"op", "login"}});
    } else if (action == "dir-logout") {
        menus_.account_request({{"op", "logout"}});
    } else if (action == "dir-web") {
        const auto base = public_lobby(a.endpoint);
        if (!base.empty()) ShellExecuteA(nullptr, "open", (base + "/standings").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (action == "dir-copy") {
        const auto& profile = a.page == Page::owner ? a.owner : a.player;
        const auto id = profile.value("id", "");
        const auto base = public_lobby(a.endpoint);
        if (account_hex(id, 24) && !base.empty())
            Rml::GetSystemInterface()->SetClipboardText(base + "/players/" + id);
    } else if (action == "dir-board" || action == "dir-previous" || action == "dir-current" ||
               action == "dir-lifetime" || (action == "dir-refresh" && a.page == Page::standings)) {
        if (action == "dir-previous" && !a.previous.empty()) a.period = a.previous;
        if (action == "dir-current" || action == "dir-board") a.period.clear();
        if (action == "dir-lifetime") a.period = "lifetime";
        if (action == "dir-refresh" && a.period == a.current_period) a.period.clear();
        a.page = Page::standings;
        a.board = nullptr;
        json body{{"op", "standings"}};
        if (!a.period.empty()) body["period"] = a.period;
        menus_.account_request(std::move(body));
    } else if (action == "dir-player" || (action == "dir-refresh" && a.page == Page::player)) {
        if (action == "dir-player") {
            if (index < 0 || static_cast<std::size_t>(index) >= a.board.size()) return;
            a.player_id = a.board[index].value("id", "");
        }
        if (!account_hex(a.player_id, 24)) return;
        a.page = Page::player;
        a.player = nullptr;
        menus_.account_request({{"op", "profile"}, {"id", a.player_id}});
    } else if (action == "dir-owner" || (action == "dir-refresh" && a.page == Page::owner)) {
        a.page = Page::owner;
        menus_.account_request({{"op", "me"}});
    } else if (a.page == Page::owner && !a.owner.is_null()) {
        if (action == "dir-save") {
            if (!valid_outfit(a.draft, a.options)) {
                a.draft = a.owner;
                a.message = "Choose available cosmetics.";
                return;
            }
            json body{{"op", "update"}};
            for (const auto key : {"avatar", "banner", "title", "badges"}) body[key] = a.draft.at(key);
            menus_.account_request(std::move(body));
        } else if (action == "dir-badge") {
            const auto& choices = a.options.at("badges");
            if (index < 0 || static_cast<std::size_t>(index) >= choices.size()) return;
            auto& badges = a.draft.at("badges");
            auto found = std::find(badges.begin(), badges.end(), choices[index]);
            if (found != badges.end()) badges.erase(found);
            else if (badges.size() < 4) badges.push_back(choices[index]);
        } else if (action == "dir-avatar" || action == "dir-title" || action == "dir-banner") {
            const auto key = action.substr(4);
            const auto& choices = a.options.at(key + "s");
            auto& value = a.draft.at(key);
            auto found = std::find(choices.begin(), choices.end(), value);
            if (found != choices.end()) value = ++found == choices.end() ? choices.front() : *found;
        }
    }
}

static std::string server_name(const nlohmann::json& room)
{
    if (room.value("code", "") == "ARENA2") return "Duels";
    auto name = room.value("name", "");
    if (room.value("mode", "") == "deathmatch" && name.find("Deathmatch") == std::string::npos)
        name = name.empty() ? "Deathmatch" : "Deathmatch / " + name;
    return name;
}

static bool official_server(const nlohmann::json& row)
{
    const auto code = row.value("code", "");
    return code == "ARENA2" || code == "DMATCH" ||
        (!row.value("playerHosted", false) && row.contains("mode"));
}

static std::string country_name(std::string code, const std::string& language)
{
    if (code.size() != 2) return code;
#ifdef _WIN32
    // Windows ships the locale data. Older installations can still show the code.
    static const auto icu = LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!icu) return code;
    static const auto open = reinterpret_cast<decltype(&uldn_open)>(GetProcAddress(icu, "uldn_open"));
    static const auto region = reinterpret_cast<decltype(&uldn_regionDisplayName)>(
        GetProcAddress(icu, "uldn_regionDisplayName"));
    static const auto close = reinterpret_cast<decltype(&uldn_close)>(GetProcAddress(icu, "uldn_close"));
    if (!open || !region || !close) return code;
#else
    constexpr auto open = uldn_open;
    constexpr auto region = uldn_regionDisplayName;
    constexpr auto close = uldn_close;
#endif

    UErrorCode error = U_ZERO_ERROR;
    auto* names = open(language.c_str(), ULDN_STANDARD_NAMES, &error);
    if (!names) return code;
    UChar result[128]{};
    const auto length = region(names, code.c_str(), result, int(std::size(result)), &error);
    close(names);
    if (U_FAILURE(error) || length <= 0 || length >= int(std::size(result))) return code;

    const std::wstring name(result, result + length);
    char utf8[4 * std::size(result)]{};
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(), length,
        utf8, int(std::size(utf8)), nullptr, nullptr);
    return count ? std::string(utf8, count) : code;
}

void PlayerScreens::join_browser_room(std::string code)
{
    if (menus_.party_busy || menus_.connecting || !menus_.party_command.is_null() || menus_.quick_host_active()) return;
    if (screen_ == Screen::online) room_join_feedback_ = true;
    code = account_trim(code);
    if (valid_quick_invite(code)) {
        menus_.duel_lobby_action("play", code);
        return;
    }
    code = directory::code_from_invite(code);
    if (code.empty()) {
        menus_.error("Enter a six-character room code or a valid invite.");
        return;
    }
    if (!menus_.account_signed_in()) {
        menus_.error("Sign in with Discord to join this server.");
        return;
    }
    menus_.duel_lobby_action("play", code);
}

void PlayerScreens::update_quick_status(const char* id, bool show)
{
    auto* status = document_->GetElementById(id);
    if (!status) return;
    const bool active = show && menus_.quick_host_active();
    status->SetClass("hidden", !active);
    if (!active) return;
    set_text_if_changed(*status,
        "<span>" + markup(menus_.quick_host_status()) + "</span>" +
        (menus_.quick_host_has_invite()
            ? "<button action='panel-quick-copy' class='es-control'>Copy invite</button>" : "") +
        "<button action='panel-quick-cancel' class='es-control'>Cancel</button>");
}

void PlayerScreens::set_home_chat_open(bool open, bool user)
{
    if (user) home_chat_expanded_ = open;
    home_chat_open_ = open;
    if (!open) {
        home_chat_people_ = false;
        home_chat_selected_ = {};
    }
    if (!document_) return;
    document_->SetClass("home-chat-open", open);
    if (auto* body = document_->GetElementById("home-chat-body")) body->SetClass("hidden", !open);
    if (auto* toggle = document_->GetElementById("home-chat-toggle")) {
        toggle->SetAttribute("aria-expanded", open ? "true" : "false");
        toggle->SetAttribute("aria-label", t(open ? "Minimize chat" : "Expand chat"));
        if (auto* chevron = toggle->QuerySelector(".menu-chevron")) {
            chevron->SetClass("menu-chevron-up", !open);
            chevron->SetClass("menu-chevron-down", open);
        }
        if (!open && user) toggle->Focus();
    }
    home_chat_focus_ = open && user;
    if (open) {
        auto* field = static_cast<Rml::ElementFormControl*>(document_->GetElementById("home-chat-input"));
        field->SetValue(home_chat_drafts_[static_cast<int>(home_chat_scope_)]);
        home_chat_scroll_.reset();
        home_chat_scroll_after_layout_ = true;
    }
}

void PlayerScreens::set_home_chat_scope(MatchChatScope scope)
{
    if (home_chat_scope_ != scope) {
        auto* input = static_cast<Rml::ElementFormControl*>(document_->GetElementById("home-chat-input"));
        home_chat_drafts_[static_cast<int>(home_chat_scope_)] = input->GetValue();
        home_chat_scope_ = scope;
        home_chat_reply_ = 0;
        input->SetValue(home_chat_drafts_[static_cast<int>(scope)]);
        home_chat_scroll_.reset();
        home_chat_scroll_after_layout_ = true;
    }
    home_chat_people_ = false;
    home_chat_selected_ = {};
}

void PlayerScreens::send_home_chat()
{
    if (!home_chat_open_) return;
    auto* field = static_cast<Rml::ElementFormControl*>(document_->GetElementById("home-chat-input"));
    const auto draft = field->GetValue();
    MatchChatMessage message{home_chat_scope_, draft, menus_.settings_.chat_name_rgb,
                             menus_.chat_reply_target, home_chat_reply_};
    message.draft = draft;
    message.draft_scope = home_chat_scope_;
    if (menus_.send_home_chat(std::move(message))) {
        home_chat_drafts_[static_cast<int>(home_chat_scope_)].clear();
        home_chat_reply_ = 0;
        field->SetValue("");
        field->Focus();
    }
}

void PlayerScreens::update_home_social()
{
    if (home_chat_expanded_ && !home_chat_open_) set_home_chat_open(true);
    seed_home_chat_capture();
    menus_.poll_home_social(home_chat_open_, home_chat_scope_, home_chat_people_);
    if (menus_.home_chat_restore_) {
        auto failed = std::exchange(menus_.home_chat_restore_, {});
        auto& draft = home_chat_drafts_[static_cast<int>(failed->draft_scope)];
        draft = std::move(failed->draft);
        if (home_chat_open_ && home_chat_scope_ == failed->draft_scope) {
            auto* input = static_cast<Rml::ElementFormControl*>(document_->GetElementById("home-chat-input"));
            input->SetValue(draft);
            home_chat_reply_ = failed->reply_to;
        }
    }
    const auto count = menus_.home_player_count_;
    const auto online_label = count
        ? std::format("<strong>{}</strong> {}", *count, markup(t(*count == 1 ? "player online" : "players online")))
        : markup(t(menus_.home_count_checked_ ? "Player count unavailable" : "Checking players online..."));
    set_text(document_, "home-online-count", online_label +
        (count && menus_.home_count_live_ ? " <span class='home-count-scope'>" + markup(t("Live")) + "</span>" : ""));
    const auto& feed = menus_.home_global_feed_;
    const auto& settings = menus_.settings_.chat;
    const auto& features = menus_.chat_features;
    const auto global_unread = settings.show_global ? feed.unread() : 0;
    const auto private_unread = settings.show_private && features.private_chat ? menus_.home_private_unread_ : 0;
    const auto badge = [](std::size_t unread) {
        if (!unread) return std::string{};
        return std::format("<span class='home-chat-unread es-red-wash'>{}</span>",
                           unread > 99 ? "99+" : std::to_string(unread));
    };
    set_text(document_, "home-chat-title", t("Chat"));
    set_text(document_, "home-chat-unread", home_chat_open_ ? std::string{} : badge(global_unread + private_unread));
    if (!home_chat_open_) return;
    if (!features.private_chat && home_chat_scope_ == MatchChatScope::private_chat)
        set_home_chat_scope(MatchChatScope::global);

    const bool direct = home_chat_scope_ == MatchChatScope::private_chat;
    const auto& chat = direct ? menus_.private_chat : feed.chat();
    const auto& recipient = menus_.chat_reply_target;
    const auto& recipient_name = menus_.chat_reply_name;
    for (const bool is_private : {false, true}) {
        auto* tab = document_->GetElementById(is_private ? "home-chat-private" : "home-chat-global");
        tab->SetClass("hidden", is_private && !features.private_chat);
        tab->SetClass("on", direct == is_private);
        tab->SetAttribute("aria-pressed", direct == is_private ? "true" : "false");
        set_text_if_changed(*tab, markup(t(is_private ? "Private" : "Global")) +
                                  badge(is_private ? private_unread : global_unread));
    }
    auto* people = document_->GetElementById("home-chat-people");
    people->SetClass("hidden", !features.private_chat);
    people->SetClass("on", home_chat_people_);
    people->SetAttribute("aria-expanded", home_chat_people_ ? "true" : "false");
    set_text(document_, "home-chat-recipient", direct ? markup(recipient_name) : "");
    auto* checkbox = document_->GetElementById("home-chat-show-global");
    if (bool(settings.show_global) != checkbox->HasAttribute("checked")) {
        home_chat_syncing_checkbox_ = true;
        if (settings.show_global) checkbox->SetAttribute("checked", "");
        else checkbox->RemoveAttribute("checked");
        home_chat_syncing_checkbox_ = false;
    }

    std::string rows;
    const auto& servers = menus_.chat_servers;
    const auto visible = chat_channel_visible(settings, home_chat_scope_, false);
    const auto own_name = menus_.chat_player_name();
    const auto now = std::chrono::steady_clock::now();
    if (visible) for (const auto& line : chat.lines()) {
        if (direct && !recipient.empty() && (line.you ? line.to_id : line.sender) != recipient) continue;
        const auto visibility = chat_visibility(settings, home_chat_scope_, line, true, false,
                                                menus_.chat_quiet(line.sender));
        if (visibility == ChatVisibility::hidden) continue;
        rows += "<div class='home-chat-line'>";
        if (settings.timestamps) {
            const auto age = std::chrono::duration_cast<std::chrono::seconds>(now - line.at).count();
            rows += "<span class='es-muted'>" + chat_time_label(age) + "</span>&#160;";
        }
        if (visibility == ChatVisibility::filtered) {
            rows += "<span class='es-muted'>" + markup(t("Filtered message")) + "</span></div>";
            continue;
        }
        auto name = markup(chat_display_name(line));
        const auto gradient = chat.gradient(line.sender);
        if (settings.name_colors && gradient[0]) {
            name = "<strong>" +
                gradient_name_markup(chat_display_name(line), gradient, settings.animate_names != 0) + "</strong>";
        } else if (settings.name_colors && line.name_rgb) name = std::format("<strong style='color: #{:06x};'>{}</strong>",
                                                                    line.name_rgb, name);
        rows += "<span class='es-muted'>[" + markup(t(home_social::channel_label(home_chat_scope_, line))) +
            "]</span>&#160;";
        if (!line.sender.empty() && !line.you) {
            rows += std::format("<span class='home-chat-inline' role='button' tabindex='0'"
                                " action='home-chat-name' item='{}'>{}</span>", line.id, name);
        } else {
            rows += name;
        }
        rows += ": ";
        if (settings.replies < 2 && !line.reply_name.empty()) {
            rows += "<span class='es-muted'>" + markup(line.reply_name);
            if (!settings.replies) rows += " " + markup(line.reply_text);
            rows += "</span> ";
        }
        const auto pos = chat_server_label_position(line.text, line.server_label, line.server_code);
        const auto text = std::string_view(line.text);
        rows += chat_mentioned(settings, text, own_name) && !line.you ? "<span class='es-red'>" : "<span class='es-soft'>";
        if (pos == text.npos) {
            rows += markup(text);
        } else {
            rows += markup(text.substr(0, pos));
            const auto server = std::ranges::find(servers, line.server_code, &ChatLiveServer::code);
            const auto* live = server == servers.end() ? nullptr : &*server;
            const auto decision = chat_join_decision(live, menus_.chat_current_server, menus_.chat_online, false);
            if (decision == ChatJoin::closed) {
                rows += "[" + markup(t("Server closed")) + "]";
            } else if (decision == ChatJoin::full || decision == ChatJoin::current) {
                rows += markup(live->label.empty() ? line.server_label : live->label);
                if (decision == ChatJoin::full) rows += " " + markup(t("Full"));
            } else {
                const bool confirm = decision == ChatJoin::confirm && menus_.chat_join_code_ == line.server_code &&
                    std::chrono::steady_clock::now() < menus_.chat_join_until_;
                const auto label = confirm ? t("Leave match?") : live->label.empty() ? line.server_label : live->label;
                rows += std::format("<span class='home-chat-inline home-chat-server' role='button' tabindex='0'"
                                    " action='home-chat-server' item='{}'>{}</span>", line.id, markup(label));
            }
            rows += markup(text.substr(pos + line.server_label.size()));
        }
        rows += "</span></div>";
    }
    if (rows.empty()) {
        const auto label = !visible ? "Chat is hidden" : direct && recipient.empty() ? "Choose a player" : "No messages yet";
        rows = "<div class='home-chat-line es-muted'>" + markup(t(label)) + "</div>";
    }
    auto* log = document_->GetElementById("home-chat-log");
    const auto scroll = log->GetScrollTop();
    const bool pinned = log->GetScrollHeight() - log->GetClientHeight() - scroll <= 4.f;
    if (set_text_if_changed(*log, rows)) {
        collect_moving_names(*log, home_chat_names_);
        if (!home_chat_scroll_after_layout_) {
            home_chat_scroll_ = pinned ? std::nullopt : std::optional<float>(scroll);
            home_chat_scroll_after_layout_ = true;
        }
    }

    auto* menu = document_->GetElementById("home-chat-menu");
    const auto& selected = home_chat_selected_;
    const bool menu_open = (home_chat_people_ && features.private_chat) || selected.action != ChatAction::none;
    menu->SetClass("hidden", !menu_open);
    menu->SetClass("home-chat-name-menu", menu_open && !home_chat_people_);
    if (menu_open) {
        std::string options;
        if (home_chat_people_) {
            for (std::size_t i = 0; i < menus_.chat_people.size(); ++i) {
                options += std::format("<button class='es-control' action='home-chat-person' item='{}'>{}</button>",
                                       i, markup(menus_.chat_people[i].name));
            }
            if (options.empty()) options = "<div class='es-muted'>" + markup(t("No players listed")) + "</div>";
        } else {
            options = "<div class='home-chat-line'>" + markup(selected.name) + "</div>";
            const auto option = [&](const char* action, const char* label) {
                options += std::format("<button class='es-control' action='home-chat-{}'>{}</button>",
                                       action, markup(t(label)));
            };
            const bool blocked = chat_blocked(settings, selected.sender);
            if (features.private_chat && !selected.discord && !blocked && selected.value)
                option("message", "Message");
            if (features.reply && selected.id && !blocked)
                option("reply", "Reply");
            option("block", blocked ? "Unblock" : "Block player");
            if (features.report && selected.id)
                option("report", home_chat_report_confirm_ ? "Confirm report" : "Report");
        }
        set_text_if_changed(*menu, options);
    }
    const bool pending = menus_.home_chat_queued_ || menus_.home_chat_sending_;
    const auto& error = menus_.home_chat_error_;
    const auto status = !error.empty() ? t(error) : pending ? t("Sending...") : !feed.available
        ? t(menus_.home_chat_checked_ ? "Global chat unavailable. Retrying..." : "Connecting to global chat...")
        : std::string{};
    auto* status_row = document_->GetElementById("home-chat-status");
    status_row->SetClass("hidden", status.empty());
    set_text_if_changed(*status_row, markup(status));
    auto* input = static_cast<Rml::ElementFormControl*>(document_->GetElementById("home-chat-input"));
    auto* send = document_->GetElementById("home-chat-send");
    const bool can_send = !pending && (direct ? chat.supported() : feed.available || features.private_chat);
    if (can_send) send->RemoveAttribute("disabled");
    else send->SetAttribute("disabled", "");
    if (pending && !input->HasAttribute("disabled")) {
        home_chat_resume_input_ = ui_.context().GetFocusElement() == input;
        input->SetAttribute("disabled", "");
    } else if (!pending && input->HasAttribute("disabled")) {
        input->RemoveAttribute("disabled");
        const auto* focus = ui_.context().GetFocusElement();
        if (std::exchange(home_chat_resume_input_, false) && (!focus || focus == document_))
            input->Focus();
    }
}

void PlayerScreens::handle_home_chat_action(Rml::Element& element, std::string_view action)
{
    if (action == "home-chat-toggle") {
        set_home_chat_open(!home_chat_open_, true);
        return;
    }
    if (!home_chat_open_ || element.HasAttribute("disabled")) return;
    if (action == "home-chat-send") {
        send_home_chat();
    } else if (action == "home-chat-settings") {
        menus_.settings_tab_ = chat_settings_tab;
        menus_.return_to_ = screen_;
        menus_.set_screen(Screen::settings);
    } else if (action == "home-chat-global" || action == "home-chat-private") {
        set_home_chat_scope(action == "home-chat-global" ? MatchChatScope::global : MatchChatScope::private_chat);
        home_chat_focus_ = true;
    } else if (action == "home-chat-people") {
        home_chat_selected_ = {};
        home_chat_people_ = !home_chat_people_;
        menus_.home_chat_due_ = {};
    } else if (action == "home-chat-person") {
        const auto i = element.GetAttribute<int>("item", -1);
        if (i < 0 || i >= static_cast<int>(menus_.chat_people.size())) return;
        const auto& person = menus_.chat_people[i];
        home_chat_people_ = false;
        home_chat_report_confirm_ = false;
        home_chat_selected_ = {{}, ChatAction::person, person.dm ? 1 : 0, 0,
                              MatchChatScope::private_chat, person.id, person.name};
    } else if (action == "home-chat-name" || action == "home-chat-server") {
        const auto& chat = home_chat_scope_ == MatchChatScope::global ? menus_.home_global_feed_.chat()
                                                                     : menus_.private_chat;
        const auto line = std::ranges::find(chat.lines(), element.GetAttribute<int>("item", -1), &LobbyChatLine::id);
        if (line == chat.lines().end()) return;
        if (action == "home-chat-server") {
            menus_.join_chat_server(line->server_code);
        } else if (!line->sender.empty() && !line->you) {
            home_chat_selected_ = {{}, ChatAction::person, 1, line->id, home_chat_scope_,
                                  line->sender, std::string(chat_display_name(*line)), {}, line->source == "discord"};
            home_chat_report_confirm_ = false;
        }
    } else if (home_chat_selected_.action != ChatAction::none) {
        const auto hit = home_chat_selected_;
        if (action == "home-chat-message" || action == "home-chat-reply") {
            const bool reply = action == "home-chat-reply";
            if (reply && !menus_.chat_features.reply) return;
            if (!reply && (!menus_.chat_features.private_chat || hit.discord)) return;
            if (!reply && !hit.value) {
                menus_.home_chat_error_ = "This player is not accepting private messages";
                return;
            }
            const auto scope = reply ? hit.scope : MatchChatScope::private_chat;
            set_home_chat_scope(scope);
            if (scope == MatchChatScope::private_chat) {
                menus_.chat_reply_target = hit.sender;
                menus_.chat_reply_name = hit.name;
                home_chat_scroll_.reset();
                home_chat_scroll_after_layout_ = true;
            }
            home_chat_reply_ = reply ? hit.id : 0;
            menus_.home_chat_error_.clear();
            home_chat_focus_ = true;
        } else if (action == "home-chat-block") {
            auto& blocked = menus_.settings_.chat.blocked;
            if (!std::erase_if(blocked, [&](const auto& entry) { return entry.id == hit.sender; }))
                blocked.push_back({hit.sender, hit.name});
            menus_.save();
            home_chat_selected_ = {};
            home_chat_focus_ = true;
        } else if (action == "home-chat-report" && menus_.chat_features.report && hit.id) {
            if (std::exchange(home_chat_report_confirm_, true) &&
                menus_.send_home_chat({hit.scope, hit.name, 0, hit.sender, hit.id, "reportChat"})) {
                home_chat_selected_ = {};
                home_chat_focus_ = true;
            }
        }
    }
}

void PlayerScreens::seed_home_chat_capture()
{
    if (home_chat_capture_seeded_ || Menus::lobby_capture_view() != "home") return;
    const auto* state = std::getenv("AIMVAL_TEST_MENU_STATE");
    if (!state || !std::string_view(state).starts_with("chat-")) return;
    home_chat_capture_seeded_ = true;
    auto fixture = nlohmann::json::parse(R"({
        "code":"GLOBAL", "chatMax":500, "features":["private","reply","report"],
        "chat":[
            {"id":1,"name":"[Discord] Nova <3","source":"discord","sender":"nova","text":"Anyone up for DM?"},
            {"id":2,"name":"Cedar","sender":"cedar","text":"Join me at [DM Sunset 2/24] & warm up",
             "server":{"code":"SUNSET","label":"[DM Sunset 2/24]"}},
            {"id":3,"name":"Lumen","sender":"lumen","text":"See you there."}
        ],
        "servers":[{"code":"SUNSET","label":"[DM Sunset 5/24]","joinable":true}],
        "people":[{"id":"cedar","name":"Cedar","dm":true},{"id":"lumen","name":"Lumen","dm":true},
                  {"id":"quill","name":"Quill","dm":false}],
        "private":{"code":"INBOX","chatMax":500,"chat":[
            {"id":1,"name":"Cedar","sender":"cedar","text":"Ready for a duel?","to":"Player"},
            {"id":2,"name":"Player","sender":"self","you":true,"text":"Give me a minute.","to":"Cedar","toId":"cedar"}
        ]}
    })");
    menus_.absorb_chat_presence(fixture);
    menus_.absorb_chat_servers(fixture);
    menus_.home_global_feed_.absorb(fixture, menus_.settings_.chat);
    menus_.settings_.chat.timestamps = 1;
    const std::string_view view(state);
    if (view == "chat-private") set_home_chat_scope(MatchChatScope::private_chat);
    if (view == "chat-global-off") menus_.settings_.chat.show_global = 0;
}

bool PlayerScreens::directory_visible() const
{
    if (menus_.screen_ == Screen::servers) return menus_.account_.page == DuelAccount::Page::servers;
    if (menus_.screen_ != Screen::drills || !document_) return false;
    const auto* list = document_->GetElementById(home_active_ ? "home-rooms" : "panel-lobbies");
    return list && list->IsVisible(true);
}

void PlayerScreens::update_home_rooms()
{
    nlohmann::json capture_rooms;
    if (Menus::lobby_capture_view() == "home" || menus_.account_capture_view_ == "card") {
        const char* state = std::getenv("AIMVAL_TEST_MENU_STATE");
        if (state && (std::string_view(state) == "one-room" || std::string_view(state) == "several-rooms")) {
            capture_rooms = nlohmann::json::array({{{"code", "ARENA2"}, {"map", "ascent"}, {"name", "Duels"}, {"count", 1},
                                          {"capacity", 2}, {"ping", 24}}});
            if (std::string_view(state) == "several-rooms") {
                capture_rooms.push_back({{"code", "PRACT2"}, {"map", "triad"}, {"name", "Community practice"},
                                         {"count", 2}, {"capacity", 4}, {"ping", 67}});
                capture_rooms.push_back({{"code", "DM2345"}, {"map", "duality"}, {"name", "NA East Deathmatch"}, {"count", 3},
                                         {"capacity", 4}, {"ping", 94}});
            }
        }
    }
    const auto& rooms = capture_rooms.is_null() ? menus_.servers : capture_rooms;
    const int open = update_room_list("home-rooms", "home-sort", rooms);
    set_text(document_, "home-rooms-title", open > 0
        ? std::format("{} ({})", t("Open servers"), open) : t("Open servers"));
    auto* list = document_->GetElementById("home-rooms");
    if (open == 0) {
        list->RemoveAttribute("data-rooms");
        set_text_if_changed(*list, "<p class='es-muted'>" + t(menus_.duel_list_failed_ ? "Lobby unavailable. Refresh to retry." :
            capture_rooms.is_null() && menus_.servers.is_null() && Menus::lobby_capture_view().empty()
                ? "Finding servers..." : "No open servers") + "</p>");
    }
}

int PlayerScreens::update_room_list(const char* list_id, const char* sort_id, const nlohmann::json& rooms)
{
    const bool home = std::string_view(list_id) == "home-rooms";
    std::vector<const nlohmann::json*> open;
    for (const auto& room : rooms) {
        if (!home && room.value("mode", "") == "deathmatch") continue;
        const int count = directory::number(room, "count");
        if (directory::unavailable(room).empty() && count >= 0 && directory::number(room, "capacity") > count)
            open.push_back(&room);
    }
    std::ranges::stable_sort(open, [&](const auto* left, const auto* right) {
        return directory::before(*left, *right, menus_.server_sort_, menus_.server_descending_);
    });
    std::string sorts;
    if (open.size() > 1) for (const auto& [key, label] : {std::pair{"ping", "Ping"}, {"count", "Players"}, {"map", "Map"}}) {
        const bool active = menus_.server_sort_ == key;
        sorts += std::format("<button class='es-control' action='dir-sort-{}' aria-pressed='{}' aria-label='{}'><span>{}</span>{}</button>",
            key, active, active ? std::format("{}, {}", label, menus_.server_descending_ ? "descending" : "ascending") : label, t(label),
            active ? std::format("<img src='/{}' aria-hidden='true'/>", ensure_tool_icon_png(lobby_cache_dir(),
                menus_.server_descending_ ? "chev-down" : "chev-up", true)) : "");
    }
    set_text_if_changed(*document_->GetElementById(sort_id), sorts);
    if (open.empty()) return 0;

    std::string rows;
    for (const auto* entry : open) {
        const auto& room = *entry;
        const auto map = room.value("map", "");
        const auto location = room.value("playerHosted", false)
            ? country_name(room.value("country", t("Unknown country")), menus_.ui_prefs_.language)
            : official_server(room) ? t("US East") : std::string{};
        const auto map_location = markup(menus_.map_name(map)) +
            (location.empty() ? "" : " (" + markup(location) + ")");
        const int ping = directory::number(room, "ping");
        const auto ping_quality = ping < 0 ? "" : ping <= 40 ? "good" : ping <= 80 ? "fair" : "poor";
        if (home) {
            const auto code = room.value("code", "");
            const bool joinable = !code.empty() && (menus_.account_signed_in() || menus_.guest_can_join(code));
            const auto name = markup(server_name(room));
            rows += std::format("<button class='home-room' {} aria-label='{}'>"
                "<menu-clip class='home-photo' data-map='{}' aria-hidden='true'/>"
                "<div class='home-room-shade'></div><div class='home-room-shade-bottom'></div>"
                "<span class='home-room-line'><strong class='home-server-name' title='{}'>{}</strong>"
                "<span class='home-room-players' aria-label='Players'><img src='/{}' aria-hidden='true'/><strong></strong></span></span>"
                "<span class='home-room-line'><span class='home-room-location'>{}</span><span class='home-ping'></span>"
                "{}</span></button>",
                joinable ? std::format("action='join-server' code='{}'", markup(code)) : "disabled='disabled'",
                joinable ? t("Join") + " " + name : name, markup(map), name, name,
                ensure_tool_icon_png(lobby_cache_dir(), "player"), map_location,
                joinable ? "<span class='home-server-join es-primary'>" + t("Join") + "</span>" : "");
            continue;
        }
        rows += std::format("<button class='home-room' action='join-server' code='{}'>"
            "<menu-clip class='home-photo' data-map='{}' aria-hidden='true'/>"
            "<div class='home-room-shade'></div><div class='home-room-shade-bottom'></div>"
            "<span class='home-room-line'><strong class='home-room-location'>{}</strong><span class='home-room-players' aria-label='Players'><img src='/{}'/><strong>{}/{}</strong></span></span>"
            "<span class='home-room-line'><span>{}</span><span class='home-ping {}'>{}</span></span></button>",
            markup(room.value("code", "")), markup(map), map_location,
            ensure_tool_icon_png(lobby_cache_dir(), "player"), directory::number(room, "count"), directory::number(room, "capacity"),
            markup(server_name(room)), ping_quality,
            directory::ping_text(room, t("Unknown")));
    }
    auto* list = document_->GetElementById(list_id);
    if (list->GetAttribute<Rml::String>("data-rooms", {}) != rows) {
        list->SetAttribute("data-rooms", rows);
        const auto scroll = list->GetScrollTop();
        list->SetInnerRML(rows);
        list->SetScrollTop(scroll);
        Rml::ElementList photos;
        list->QuerySelectorAll(photos, ".home-photo");
        for (auto* photo : photos)
            update_pause_map_art(*photo, photo->GetAttribute<Rml::String>("data-map", {}));
    }
    if (home) {
        for (std::size_t index = 0; index < open.size(); ++index) {
            auto* row = list->GetChild(static_cast<int>(index));
            const auto& room = *open[index];
            set_text_if_changed(*row->QuerySelector(".home-room-players strong"),
                std::format("{}/{}", directory::number(room, "count"), directory::number(room, "capacity")));
            auto* ping = row->QuerySelector(".home-ping");
            const int ms = directory::number(room, "ping");
            ping->SetClassNames(ms < 0 ? "home-ping" : ms <= 40 ? "home-ping good" :
                ms <= 80 ? "home-ping fair" : "home-ping poor");
            set_text_if_changed(*ping, directory::ping_text(room, t("Unknown")));
        }
    }
    return static_cast<int>(open.size());
}

void PlayerScreens::update_servers()
{
    using Page = DuelAccount::Page;
    using nlohmann::json;
    auto& a = menus_.account_;
    const bool browser = a.page == Page::servers;
    const bool standings = a.page == Page::standings;
    const bool owner = a.page == Page::owner;
    document_->SetClass("standings-page", standings);
    document_->SetClass("directory-light", theme_ && theme_->name == "Light");
    const auto button = [](std::string action, std::string label, int index = -1, std::string style = "es-control") {
        return std::format("<button class='{}' action='dir-{}' index='{}'>{}</button>",
                           style, action, index, markup(label));
    };
    set_text(document_, "directory-title", browser ? "Servers" : standings ? "Standings" : "Profile");
    document_->GetElementById("directory-tools")->SetProperty("display", browser ? "flex" : "none");
    std::string nav, head, rows;
    if (browser) {
        if (a.signing_in()) nav = button("cancel", "Cancel sign-in");
        else {
            nav = button("board", "Standings");
            if (!a.owner.is_null()) nav += button("owner", a.owner.value("name", "")) + button("logout", "Sign out");
            else if (!public_lobby(a.endpoint).empty() &&
                     (!menus_.duel_list_.contains("discordAvailable") || menus_.duel_list_["discordAvailable"] == true))
                nav += button("login", "Sign in with Discord");
        }
        set_text(document_, "directory-filters",
            button("map", menus_.server_map_.empty() ? "All maps" : menus_.map_name(menus_.server_map_)) +
            button("abilities", menus_.server_abilities_ == 0 ? "Any abilities" :
                                menus_.server_abilities_ == 1 ? "Abilities on" : "Abilities off") +
            button("open", menus_.server_open_ ? "Open slots" : "All servers"));
        const auto sort = [&](std::string key, std::string label, bool wide = false, std::string_view extra = "") {
            const bool active = menus_.server_sort_ == key;
            const auto direction = menus_.server_descending_ ? "descending" : "ascending";
            const auto icon = active ? std::format("<img class='directory-sort-icon' src='/{}' aria-hidden='true'/>",
                ensure_tool_icon_png(lobby_cache_dir(), menus_.server_descending_ ? "chev-down" : "chev-up")) : "";
            const auto accessible = active ? std::format("{}, {}", label, direction) : label;
            return std::format("<button class='{}{}es-quiet directory-label' action='dir-sort-{}' aria-label='{}'>{}{}</button>",
                wide ? "wide " : "directory-compact ", extra, key, markup(accessible), markup(label), icon);
        };
        head = "<div class='directory-row es-muted'><span class='directory-photo-slot'></span>" + sort("name", "Server", true) +
            sort("map", "Map", true, "directory-map ") + "<span class='directory-location directory-label'>" + t("Location") + "</span>" +
            sort("count", "Players") + sort("ping", "Ping") +
            "<span class='rules directory-label'>Abilities</span><span class='directory-compact directory-label'>Time left</span>"
            "<span class='directory-join'></span></div>";
        std::vector<const json*> visible;
        for (const auto& row : menus_.servers) {
            if (!menus_.server_map_.empty() && row.at("map") != menus_.server_map_) continue;
            if (menus_.server_abilities_ && (!row.contains("abilities") ||
                row.at("abilities") != (menus_.server_abilities_ == 1))) continue;
            if (menus_.server_open_ && (!directory::unavailable(row).empty() ||
                directory::number(row, "count") < 0 || directory::number(row, "capacity") < 0)) continue;
            visible.push_back(&row);
        }
        std::stable_sort(visible.begin(), visible.end(), [&](const json* left, const json* right) {
            if (menus_.server_sort_ == "name") {
                const auto a = server_name(*left), b = server_name(*right);
                return menus_.server_descending_ ? a > b : a < b;
            }
            return directory::before(*left, *right, menus_.server_sort_, menus_.server_descending_);
        });
        for (const auto* entry : visible) {
            const auto& row = *entry;
            const auto code = row.value("code", "");
            const auto blocked = directory::unavailable(row);
            const bool joinable = !code.empty() && (menus_.account_signed_in() || menus_.guest_can_join(code));
            const int ping = directory::number(row, "ping"), seconds = directory::number(row, "secondsLeft");
            const int count = directory::number(row, "count"), capacity = directory::number(row, "capacity");
            const std::string unknown = row.value("arena", false) ? "Unknown" : "";
            std::string rules = unknown;
            if (row.contains("abilities")) {
                if (row.at("abilities") == true) {
                    rules = "On";
                    if (row.contains("allowedAgents")) for (const auto& agent : row.at("allowedAgents"))
                        rules += " " + agent.get<std::string>();
                } else rules = row.value("forceDefaultModel", false) ? "Off, default model" : "Off";
            }
            const auto map = row.value("map", "");
            const auto location = row.value("playerHosted", false)
                ? country_name(row.value("country", t("Unknown")), menus_.ui_prefs_.language)
                : official_server(row) ? t("US East") : std::string{};
            const auto photo = "ui/menu/maps/" + map + "-large.jpg";
            const auto art = has_asset(photo) ? std::format("still='/{}'", markup(photo)) : "";
            const auto ping_class = ping < 0 ? "" : ping <= 40 ? "directory-good" : ping <= 80 ? "directory-fair" : "directory-poor";
            rows += std::format("<div class='directory-row {}'><menu-clip class='directory-photo-slot' {} aria-hidden='true'/><strong class='wide'>{}</strong>"
                "<span class='wide directory-map'>{}</span><span class='directory-location'>{}</span>"
                "<span class='directory-compact'>{}</span><span class='directory-compact directory-ping {}'>{}</span>"
                "<span class='rules'>{}</span><span class='directory-compact'>{}</span>{}</div>", code == menus_.selected_code_ ? "es-red-wash" : "es-raised", art,
                markup(server_name(row)), markup(menus_.map_name(map)), markup(location),
                count < 0 || capacity < 0 ? "Unknown" : std::format("{}/{}", count, capacity), ping_class,
                directory::ping_text(row, t("Unknown")), markup(rules),
                row.value("mode", "") == "deathmatch" ? "Endless" : seconds < 0 ? unknown : std::format("{}:{:02}", seconds / 60, seconds % 60),
                blocked.empty() ? std::format("<button action='join-server' code='{}' class='{} directory-join'{}>{}</button>",
                                              markup(code), joinable ? "es-primary" : "es-control",
                                              joinable ? "" : " disabled='disabled'", t("Join"))
                                : "<span class='es-muted directory-join'>" + t(blocked) + "</span>");
        }
        if (rows.empty()) rows = menus_.duel_list_failed_ ? "Lobby unavailable. Refresh to retry." :
            menus_.servers.is_null() ? "Finding servers..." : menus_.servers.empty() ? "No servers available" :
            "No servers match these filters";
    } else {
        const auto stats = [](const json& row) {
            const auto rate = standings_headshot_rate(row);
            return std::format("<span>{}</span><span>{}</span><span>{}</span><span>{}</span><span>{}</span><span>{}</span>",
                row.at("wins").get<std::uint64_t>(), row.at("losses").get<std::uint64_t>(),
                row.at("draws").get<std::uint64_t>(), row.at("kills").get<std::uint64_t>(),
                row.at("deaths").get<std::uint64_t>(), rate >= 0 ? std::format("{:.1f}%", 100.0 * rate) : "N/A");
        };
        const std::string columns = "<span>Wins</span><span>Losses</span><span>Draws</span>"
                                    "<span>Kills</span><span>Deaths</span><span>HS %</span></div>";
        try {
            if (standings) {
                const auto period = [](std::string_view action, std::string_view label, bool selected) {
                    return std::format("<button class='es-control {}' action='dir-{}' aria-pressed='{}'>{}</button>",
                                       selected ? "es-red-wash" : "", action, selected, markup(label));
                };
                nav = period("current", t("Current"), a.period.empty() || a.period == a.current_period);
                if (!a.previous.empty()) nav += period("previous", a.previous, a.period == a.previous);
                nav += period("lifetime", t("Lifetime"), a.period == "lifetime");
                if (!public_lobby(a.endpoint).empty()) nav += button("web", "Website");
                set_text(document_, "directory-title", a.period.empty() ? "Standings" :
                         "Standings / " + markup(a.period == "lifetime" ? "Lifetime" : a.period));
                head = "<div class='directory-row standings-row es-muted'>";
                for (const auto& [key, label] : {std::pair{"place", "Place"}, {"name", "Player"}, {"wins", "Wins"},
                         {"losses", "Losses"}, {"draws", "Draws"}, {"kills", "Kills"}, {"deaths", "Deaths"}, {"headshots", "HS %"}}) {
                    const bool sorted = standings_sort_ == key;
                    const bool player_column = std::string_view(key) == "name";
                    const auto name = t(label);
                    const auto icon = sorted ? std::format("<img class='directory-sort-icon' src='/{}' aria-hidden='true'/>",
                        ensure_tool_icon_png(lobby_cache_dir(), standings_descending_ ? "chev-down" : "chev-up")) : "";
                    head += std::format("<button class='es-quiet directory-label {}' action='dir-board-sort-{}' aria-label='{}'>{}</button>",
                        player_column ? "wide" : "", key,
                        markup(sorted ? name + ", " + t(standings_descending_ ? "descending" : "ascending") : name),
                        player_column ? markup(name) + icon : icon + markup(name));
                }
                head += "</div>";
                const auto fallback = ensure_account_avatar_png(lobby_cache_dir(), {}, "standings");
                bool has_own_row = false;
                for (const auto index : standings_order(a.board, standings_sort_, standings_descending_)) {
                    const auto& row = a.board[index];
                    const bool own = menus_.account_signed_in() && is_own_standing(row, menus_.account_profile_.discord_id);
                    has_own_row |= own;
                    const auto key = Menus::standing_avatar_key(row);
                    const auto name = row.at("name").get<std::string>();
                    const auto style = menus_.standings_styles_.find(row.value("id", ""));
                    const auto& settings = menus_.settings_.chat;
                    const auto name_markup = settings.name_colors && style != menus_.standings_styles_.end()
                        ? gradient_name_markup(name, style->second, settings.animate_names != 0) : markup(name);
                    const auto profile = std::format("<menu-clip class='standing-avatar' still='/{}' data-avatar-key='{}' aria-hidden='true'/>"
                        "<span class='standing-name' title='{}' translate='no'>{}</span>{}", markup(fallback), markup(key), markup(name), name_markup,
                        own ? "<strong class='es-red'>" + markup(t("You")) + "</strong>" : "");
                    rows += std::format("<div class='directory-row standings-row {} {}'><span>{}</span>{}{}</div>",
                        index < 3 ? "standing-top" : "", own ? "standing-self es-red-wash" : "", index + 1,
                        account_hex(row.value("id", ""), 24)
                            ? std::format("<button class='wide standing-profile es-control' action='dir-player' index='{}'>{}</button>", index, profile)
                            : "<div class='wide standing-profile'>" + profile + "</div>", stats(row));
                }
                if (has_own_row) nav += button("my-place", t("My place"));
                if (a.board.is_array() && a.board.empty()) rows = t("No results for this period");
                if (a.board.is_null() && !a.message.empty()) rows = t("Could not load standings. Refresh to retry.");
            } else {
                const auto& profile = owner ? a.draft : a.player;
                if (!profile.is_null()) {
                    nav = "<button action='dir-copy' class='es-control es-icon-control' aria-label='" +
                          markup(t("Copy profile link")) + "'><svg class='lab-icon' src='/ui/screens/chrome/copy.svg' aria-hidden='true'/></button>";
                    if (owner) nav += button("save", "Save");
                    const auto& avatar = profile.at("avatar");
                    const auto& banner = profile.at("banner");
                    const auto shape = avatar == "Orbit" ? "orbit" : avatar == "Summit" ? "summit" :
                                       avatar == "Bolt" ? "bolt" : "compass";
                    const auto tint = banner == "Ember" ? "es-red-line" : banner == "Moss" ? "es-rank-ascendant" :
                                      banner == "Slate" ? "es-rank-iron" : "es-rank-platinum";
                    head = std::format("<div class='identity es-raised'><div class='stripe {}'></div>"
                        "<div class='stripe second {}'></div><div class='portrait es-bg {}'>"
                        "<div class='first {}'></div><div class='last es-rank-silver'></div></div>"
                        "<div class='identity-name'><div>{}</div><span class='es-muted'>{}</span></div>",
                        tint, tint, shape, tint, markup(profile.at("name").get<std::string>()),
                        markup(profile.at("title").get<std::string>()));
                    const auto& badges = profile.at("badges");
                    for (const auto& badge : badges)
                        head += "<span class='profile-badge es-panel es-line-2'>" + markup(badge.get<std::string>()) + "</span>";
                    head += "</div>";
                    if (owner) {
                        head += "<div class='duel-actions outfit'>";
                        for (const std::string key : {"avatar", "banner", "title"})
                            head += button(key, title_case(key) + " " + profile.at(key).get<std::string>());
                        head += "</div><div class='duel-actions outfit'><span>Badges</span>";
                        int index = 0;
                        for (const auto& badge : a.options.at("badges")) {
                            const bool picked = std::find(badges.begin(), badges.end(), badge) != badges.end();
                            head += button("badge", (picked ? "Remove " : "Add ") + badge.get<std::string>(), index++,
                                           picked ? "es-primary" : "es-control");
                        }
                        head += "</div>";
                    }
                    head += "<div class='directory-row es-muted'><span class='wide'>Period</span>" + columns;
                    rows = "<div class='directory-row es-raised'><span class='wide'>" +
                           markup(profile.at("period").get<std::string>()) + "</span>" + stats(profile.at("season")) +
                           "</div><div class='directory-row es-raised'><span class='wide'>Lifetime</span>" +
                           stats(profile.at("lifetime")) + "</div>";
                }
            }
        } catch (const json::exception&) {
            rows = "Invalid account data. Refresh to retry.";
        }
        if (a.request.valid()) rows = t(standings ? "Loading standings..." : "Loading...");
    }
    set_text(document_, "account-error", standings && a.board.is_null() ? "" : markup(a.message));
    set_text(document_, "account-nav", nav);
    const auto* focused = ui_.context().GetFocusElement();
    const auto sort_focus = focused ? focused->GetAttribute<Rml::String>("action", {}) : std::string{};
    auto* header = document_->GetElementById("directory-head");
    if (set_text_if_changed(*header, head) && sort_focus.starts_with("dir-board-sort-")) {
        if (auto* control = document_->QuerySelector(std::format("[action='{}']", sort_focus))) control->Focus(true);
    }
    if (rows.empty()) rows = browser ? "No servers available" : "No account data available";
    if (rows.front() != '<') rows = "<div class='directory-state es-muted'>" + markup(rows) + "</div>";
    auto* list = document_->GetElementById("server-list");
    const auto scroll = list->GetScrollTop();
    if (set_text_if_changed(*list, rows)) {
        collect_moving_names(*list, standings_names_);
        list->SetScrollTop(scroll);
    }
}

void PlayerScreens::collect_moving_names(Rml::Element& list, MovingNames& names)
{
    names.clear();
    Rml::ElementList elements;
    list.QuerySelectorAll(elements, ".moving-name");
    for (auto* element : elements) {
        const auto color = [&](const char* key) { return static_cast<std::uint32_t>(element->GetAttribute<int>(key, 0)); };
        names.emplace_back(element, NameGradient{{color("data-first"), color("data-middle"), color("data-last")},
            {element->GetAttribute<int>("data-speed", 100), element->GetAttribute<int>("data-scale", 100),
             element->GetAttribute<int>("data-right", 1) != 0}, true});
    }
}

void PlayerScreens::animate_names(Rml::Element& list, const MovingNames& names)
{
    if (names.empty()) return;
    const float top = list.GetAbsoluteOffset(Rml::BoxArea::Content).y;
    const float bottom = top + list.GetClientHeight();
    const double now = double(av::monotonic_ns()) / 1e9;
    for (const auto& [name, style] : names) {
        const float y = name->GetAbsoluteOffset(Rml::BoxArea::Border).y;
        if (y >= bottom || y + name->GetOffsetHeight() <= top) continue;
        const int count = name->GetNumChildren();
        const float scale = 100.f / style.motion.scale;
        const double phase = name_gradient_phase(style, now);
        for (int i = 0; i < count; ++i) {
            const float position = count > 1 ? float(i) / float(count - 1) : .5f;
            const auto rgb = gradient_rgb(style, moving_gradient_position(position, scale, phase));
            const Rml::Colourb color((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
            auto* glyph = name->GetChild(i);
            const auto* last = glyph->GetLocalProperty(Rml::PropertyId::Color);
            if (last && last->Get<Rml::Colourb>() == color) continue;
            glyph->SetProperty(Rml::PropertyId::Color, Rml::Property(color, Rml::Unit::COLOUR));
        }
    }
}

void PlayerScreens::update_standings_avatars()
{
    using namespace std::chrono_literals;
    if (standings_avatar_request_.valid() && standings_avatar_request_.wait_for(0s) == std::future_status::ready) {
        try {
            for (auto& row : standings_avatar_request_.get())
                standings_avatars_.insert_or_assign(std::move(row.avatar_key), std::move(row.avatar));
        } catch (const std::exception&) { /* Keep the fallback avatars. */ }
    }
    auto* list = document_->GetElementById("server-list");
    const float top = list->GetAbsoluteOffset(Rml::BoxArea::Content).y;
    const float bottom = top + list->GetClientHeight();
    std::vector<Menus::HomeStanding> pending;
    Rml::ElementList avatars;
    list->QuerySelectorAll(avatars, ".standing-avatar");
    for (auto* avatar : avatars) {
        const auto key = avatar->GetAttribute<Rml::String>("data-avatar-key", {});
        if (key.empty()) continue;
        if (const auto cached = standings_avatars_.find(key); cached != standings_avatars_.end()) {
            if (!cached->second.empty()) {
                const auto path = "/" + cached->second;
                if (avatar->GetAttribute<Rml::String>("still", {}) != path) avatar->SetAttribute("still", path);
            }
        } else if (!standings_avatar_request_.valid() && pending.size() < 3) {
            const float y = avatar->GetAbsoluteOffset(Rml::BoxArea::Border).y;
            if (y + avatar->GetOffsetHeight() > top && y < bottom) {
                pending.push_back({{}, key, {}, 0});
                standings_avatars_.try_emplace(key);
            }
        }
    }
    if (!pending.empty()) {
        try {
            standings_avatar_request_ = std::async(std::launch::async, Menus::cache_home_avatars, std::move(pending));
        } catch (const std::system_error&) { /* Keep the fallback avatars. */ }
    }
    Rml::ElementList names;
    list->QuerySelectorAll(names, ".standing-name");
    for (auto* name : names) fit_menu_label(*name);
}

void PlayerScreens::initialize_duel_panel()
{
    const auto select = [&](const char* id) -> Rml::ElementFormControlSelect& {
        return *static_cast<Rml::ElementFormControlSelect*>(document_->GetElementById(id));
    };
    auto& maps = select("panel-map");
    maps.Add("Random", "random");
    for (const auto id : av::sim::upstream_map_ids()) {
        maps.Add(markup(menus_.map_name(std::string(id))), std::string(id));
    }
    maps.SetValue(menus_.settings_.duel_map);
    auto& weapons = select("panel-weapon");
    weapons.Add("Any", "any");
    for (const auto& [tier, list] : menus_.duel_weapon_tiers_) {
        for (const auto& weapon : list) weapons.Add(markup(title_case(weapon)), weapon);
        weapons.Add(markup("Random from " + tier), "random-" + tier);
    }
    weapons.SetValue(menus_.settings_.duel_weapon);
    for (const auto* id : {"panel-bot-rank", "home-bot-rank"}) {
        auto& bots = select(id);
        for (const auto index : duel_bot_display_order) {
            const auto rank = duel_bot_ids[index];
            bots.Add(std::string(duel_bot_label(rank)), std::string(rank));
        }
        bots.SetValue(std::string(duel_bot_ids.at(menus_.settings_.duel_bot_rank)));
    }
    auto& bot_server = select("panel-bot-server");
    bot_server.Add("This PC", "0");
    bot_server.Add("Official (NAE)", "1");
    bot_server.SetValue(std::to_string(menus_.settings_.duel_bot_server));
    auto& friend_server = select("panel-friend-server");
    friend_server.Add("Official (NAE)", "0");
    friend_server.Add("Host on this PC", "1");
    friend_server.SetValue(std::to_string(menus_.settings_.duel_friend_server));
    static_cast<Rml::ElementFormControl*>(document_->GetElementById("panel-code"))
        ->SetValue(menus_.duel_panel_code_);
    duel_panel_markup_ = {};
    update_duel_panel_ = true;
}

void PlayerScreens::change_duel_panel_control(Rml::Element& target)
{
    auto& field = static_cast<Rml::ElementFormControl&>(target);
    auto value = field.GetValue();
    if (target.GetId() == "panel-code") {
        const bool short_code = value.size() <= 6 &&
            value.find('/') == value.npos && value.find('-') == value.npos &&
            value.find('_') == value.npos;
        if (short_code) {
            for (auto& c : value) {
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            }
        }
        menus_.duel_panel_code_ = value;
        if (field.GetValue() != value) field.SetValue(value);
        return;
    }
    if (value.empty() || target.GetId() == "panel-visibility") return;
    auto& settings = menus_.settings_;
    if (target.GetId() == "panel-bot-server" || target.GetId() == "panel-friend-server") {
        if (value != "0" && value != "1") return;
        (target.GetId() == "panel-bot-server" ? settings.duel_bot_server
                                              : settings.duel_friend_server) = value == "1";
        menus_.save();
        update_duel_panel_ = true;
        return;
    }
    if (target.GetId() == "panel-map") settings.duel_map = value;
    if (target.GetId() == "panel-weapon") settings.duel_weapon = value;
    if (target.GetId() == "panel-bot-rank" || target.GetId() == "home-bot-rank") {
        const auto rank = std::ranges::find(duel_bot_ids, value);
        if (rank == duel_bot_ids.end()) return;
        const auto index = static_cast<int>(rank - duel_bot_ids.begin());
        if (settings.duel_bot_rank == index) return;
        settings.duel_bot_rank = index;
        for (const auto* id : {"panel-bot-rank", "home-bot-rank"})
            static_cast<Rml::ElementFormControl*>(document_->GetElementById(id))->SetValue(value);
    }
    menus_.save();
}

void PlayerScreens::update_duel_panel()
{
    const auto& rooms = menus_.servers;
    const auto empty = [](std::string_view value) {
        return std::format("<div class='dh-note es-muted'>{}</div>", value);
    };
    std::string lobbies;
    if (menus_.duel_list_failed_) {
        lobbies = empty("Lobby service unavailable. Refresh to retry.");
    } else if (rooms.is_null()) {
        lobbies = empty("Loading lobbies...");
    } else {
        const bool any = update_room_list("panel-lobbies", "panel-sort", rooms) > 0;
        duel_panel_markup_[0].clear();
        if (!any) lobbies = empty("No open lobbies. Host one or enter a code.");
    }

    std::string stats;
    if (menus_.duel_stats_[0].scenes == 0 && menus_.duel_stats_[1].scenes == 0) {
        stats = empty("No duel stats yet");
    } else {
        stats = "<div class='dh-stat-row es-muted'><span></span><span>Players</span><span>Bots</span></div>";
        const auto stat = [&](std::string_view label, auto format) {
            stats += std::format("<div class='dh-stat-row'><span class='es-soft'>{}</span>"
                                 "<span>{}</span><span>{}</span></div>", label,
                                 format(menus_.duel_stats_[0]), format(menus_.duel_stats_[1]));
        };
        const auto ms = [](std::optional<double> value) {
            return value ? std::format("{:.0f}", *value) : std::string("-");
        };
        const auto percent = [](std::optional<double> value) {
            return value ? std::format("{:.0f}%", *value * 100) : std::string("-");
        };
        stat("Scenes", [](const auto& s) { return s.scenes; });
        stat("Won", [](const auto& s) { return s.won; });
        stat("Win rate", [](const auto& s) {
            return s.scenes ? std::format("{:.0f}%", 100.0 * s.won / s.scenes) : std::string("-");
        });
        stat("Reaction (ms)", [&](const auto& s) { return ms(s.reactionMs); });
        stat("Time to kill (ms)", [&](const auto& s) { return ms(s.timeToKillMs); });
        stat("First shot", [&](const auto& s) { return percent(s.firstShotAccuracy); });
        stat("Counter strafe", [&](const auto& s) { return percent(s.counterStrafeRate); });
    }

    std::string history;
    for (std::size_t i = 0; i < menus_.duel_history_.size(); ++i) {
        const auto& record = menus_.duel_history_[i];
        const auto opponent = record.opponent.empty()
            ? (record.bot ? std::string("Bot") : std::string("Opponent")) : record.opponent;
        const auto outcome = record.skipped ? std::string("Skipped")
            : record.won ? std::string("Won")
            : record.outcome == av::sim::DuelOutcome::timeout ? std::string("Draw")
            : record.outcome == av::sim::DuelOutcome::trade ? std::string("Trade")
            : record.outcome == av::sim::DuelOutcome::abandoned ? std::string("Abandoned")
            : std::string("Lost");
        const auto outcome_class = record.skipped ? "es-muted" : record.won ? "es-green"
            : record.outcome == av::sim::DuelOutcome::timeout ? "es-muted"
            : "es-red-2";
        const auto scene = record.sceneId.empty()
            ? std::format("Scene {}", record.scene) : record.sceneId;
        history += std::format(
            "<button class='dh-hist es-quiet' action='open-duel-history' index='{}'>"
            "<span class='dh-hist-result {}'>{}</span>"
            "<span class='dh-hist-main'><span>{} · {}</span>"
            "<span class='dh-hist-scene es-muted'>{}</span></span></button>",
            i, outcome_class, outcome,
            markup(record.map.empty() ? "Duel" : menus_.map_name(record.map)),
            markup(opponent), markup(scene));
    }
    if (history.empty()) history = empty("No duels played yet");

    const auto& account = menus_.account_;
    const bool signed_in = menus_.account_signed_in();
    std::string who;
    if (signed_in) {
        who = std::format("<span class='dh-account-name es-soft'><span class='es-muted'>Signed in as </span>{}</span>"
                          "<button action='servers' class='dh-small es-quiet'>Account</button>",
                          markup(menus_.account_profile_.effective_name()));
    }

    const auto update = [&](std::size_t index, const char* id, std::string rml) {
        if (duel_panel_markup_[index] != rml) {
            auto* element = document_->GetElementById(id);
            if (!element) return;
            const auto scroll = element->GetScrollTop();
            element->SetInnerRML(rml);
            element->SetScrollTop(scroll);
            duel_panel_markup_[index] = std::move(rml);
        }
    };
    if (!lobbies.empty()) {
        document_->GetElementById("panel-lobbies")->RemoveAttribute("data-rooms");
        update(0, "panel-lobbies", std::move(lobbies));
    }
    update(1, "panel-stats", std::move(stats));
    update(2, "panel-history", std::move(history));
    update(3, "panel-account", std::move(who));
    if (auto* account_row = document_->GetElementById("panel-account"))
        account_row->SetClass("hidden", !signed_in);
    const bool quick = menus_.quick_host_enabled();
    const bool this_pc = menus_.settings_.duel_friend_server == 1;
    const bool guest_ok = quick && menus_.quick_host_guest_ok();
    document_->GetElementById("panel-visibility-field")->SetClass("hidden",
        !this_pc || !signed_in || !menus_.quick_host_public_ok());
    document_->GetElementById("panel-capacity-field")->SetClass("hidden",
        !this_pc || !menus_.quick_host_arena_ok());
    document_->GetElementById("panel-quick-warn")->SetClass("hidden", !this_pc || !quick);
    document_->GetElementById("panel-quick-join-warn")->SetClass("hidden", !quick);
    document_->GetElementById("panel-quick-host")->SetClass("hidden", !this_pc);
    document_->GetElementById("panel-host")->SetClass("hidden", this_pc);
    for (const char* id : {"panel-host", "panel-join", "panel-quick-host"}) {
        if (auto* button = document_->GetElementById(id)) {
            const bool usable = signed_in || (guest_ok && std::string_view(id) != "panel-host");
            if (usable) button->RemoveAttribute("disabled");
            else button->SetAttribute("disabled", "disabled");
        }
    }
    if (auto* prompt = document_->GetElementById("duel-signin-prompt")) {
        prompt->SetClass("hidden", signed_in);
        if (!signed_in) {
            const std::string prompt_rml = account.signing_in()
                ? "<span class='es-soft'>Waiting for Discord sign in...</span>"
                  "<button action='account-cancel-sign-in' class='es-control'>Cancel</button>"
                : "<span class='es-soft'>Sign in with Discord to host or join a server.</span>"
                  "<button action='account-sign-in' class='es-primary'>Sign in</button>";
            set_text(document_, "duel-signin-prompt", prompt_rml);
        }
    }
    if (auto* quick_el = document_->GetElementById("panel-quick-status")) {
        const bool active = menus_.quick_host_active();
        quick_el->SetClass("hidden", !active);
        if (active) {
            std::string quick_rml = std::format(
                "<span class='dh-quick-text es-soft'>{}</span>",
                markup(menus_.quick_host_status()));
            if (menus_.quick_host_has_invite()) {
                quick_rml += "<button action='panel-quick-copy' class='dh-small es-control'>Copy invite</button>";
            }
            quick_rml += "<button action='panel-quick-cancel' class='dh-small es-quiet'>Cancel</button>";
            set_text(document_, "panel-quick-status", quick_rml);
        } else {
            set_text(document_, "panel-quick-status", {});
        }
    }
}

void PlayerScreens::close_replay()
{
    if (!menus_.replay_open_) return;
    av::sim::playlist_resume(playlist_deadline_, replay_opened_, std::chrono::steady_clock::now());
    menus_.replay_open_ = false;
    menus_.practice_playback_.pause();
}

void PlayerScreens::update_content()
{
    if (document_) {
        apply_motion_classes(document_, menus_.settings_.interface_mode == InterfaceMode::performance);
    }
    if (i18n_.code() != menus_.ui_prefs_.language) {
        i18n_ = I18nCatalog::load(data_, menus_.ui_prefs_.language);
    }
    apply_translations();
    set_text(document_, "tb-sens-val", std::format("{:.3f}", menus_.settings_.sensitivity));
    if (screen_ == Screen::creator) {
        if (auto* header = document_->GetElementById("lab-header")) {
            header->QuerySelector("[action=nav-workshop]")->SetClass("on", workshop_open_);
            header->QuerySelector("[action=nav-creator-page]")->SetClass("on", !workshop_open_);
        }
    }
    if (screen_ == Screen::match_overlay) {
        return;
    }
    if (screen_ == Screen::buy_menu) {
        update_buy_menu();
        return;
    }
    if (screen_ == Screen::drills) {
        update_lobby();
        return;
    }
    if (screen_ == Screen::online) {
        update_online();
        return;
    }
    if (screen_ == Screen::duel_lobby) {
        update_duel_lobby();
        return;
    }
    if (screen_ == Screen::servers) {
        update_servers();
        return;
    }
    if (screen_ == Screen::online_hud) {
        if (auto* room = document_->GetElementById("spectator-panel"))
            room->SetProperty("display", room_status_.empty() ? "none" : "inline-block");
        std::string status;
        std::string_view remaining = room_status_;
        bool first = true;
        while (!remaining.empty()) {
            const auto separator = remaining.find(" | ");
            status += std::format("<span class='{}'>{}</span>",
                first ? "es-red-wash es-text" : "es-line es-soft", markup(remaining.substr(0, separator)));
            if (separator == remaining.npos) break;
            remaining.remove_prefix(separator + 3);
            first = false;
        }
        set_text(document_, "spectator-status", status);
        return;
    }
    if (screen_ == Screen::settings) {
        update_settings();
        return;
    }
    if (screen_ == Screen::collection) {
        update_collection();
        return;
    }
    if (screen_ == Screen::calibration) {
        update_calibration();
        return;
    }
    if (screen_ == Screen::agent_picker || screen_ == Screen::server_agent_picker) {
        update_agent_picker();
        return;
    }
    if (screen_ == Screen::creator) {
        update_creator();
        if (auto* panel = document_->GetElementById("workshop-panel")) panel->SetClass("is-hidden", !workshop_open_);
        if (auto* bar = document_->GetElementById("creator-bar")) bar->SetClass("is-hidden", workshop_open_);
        if (auto* shell = document_->GetElementById("creator-shell")) shell->SetClass("is-hidden", workshop_open_);
        if (auto* toolbar = document_->GetElementById("creator-toolbar")) toolbar->SetClass("is-hidden", workshop_open_);
        set_text(document_, "workshop-status", markup(creator_status_));
        return;
    }
    if (screen_ == Screen::duel_setups) {
        update_duel_setups();
        return;
    }
    if (screen_ == Screen::combat_report) {
        update_combat_report();
        return;
    }
    if (screen_ == Screen::duel_summary) {
        update_duel_summary();
        return;
    }

    if (screen_ == Screen::loading || screen_ == Screen::connecting) {
        update_loading();
        return;
    }

    const auto& drill = menus_.selected();
    set_text(document_, "drill-name", markup(drill.name));

    if (screen_ == Screen::results) {
        const auto& result = menus_.result_;
        const auto verdict = verdict_label(result.end_reason);
        auto* badge = document_->GetElementById("verdict");
        badge->SetProperty("display", verdict == "Results" ? "none" : "block");
        set_text(document_, "verdict", t(verdict));
        set_text(document_, "time", std::format("{:.1f} s", result.seconds));
        set_text(document_, "score", result.score ? std::format("{:.0f}", *result.score) : "-");
        set_text(document_, "hit-rate",
                 result.hit_rate ? std::format("{:.1f}%", *result.hit_rate * 100) : "-");
        set_text(document_, "kills", result.kills ? std::format("{}", *result.kills) : "-");

        std::string records;
        for (size_t i = 0; i < ranks.size(); ++i) {
            if (result.best_scores[i]) {
                const bool current = int(i) == result.rank;
                records += std::format(
                    "<div class='result-record es-line {} {}'><span>{}</span><span>{}</span></div>",
                    rank_classes[i], current ? "es-red-wash" : "",
                    t(ranks[i]), result.record_text(*result.best_scores[i]));
            }
        }
        set_text(document_, "records",
                 records.empty() ? std::format("<span class='es-muted'>{}</span>",
                                               t("Your rank records will show up here."))
                                 : records);
        update_more_drills();
        auto movement = result.movement_summary;
        if (Menus::lobby_capture_view() == "movement-result" || Menus::lobby_capture_view() == "preaim-result") {
            movement.emplace();
            movement->shots = 20;
            movement->clean_shots = 15;
            movement->deadzone_shots = 6;
            movement->crouch_shots = 4;
            movement->overlaps = 2;
            movement->strafes = {4, 0.72};
            movement->bursts = {3, 0.36};
        }
        std::string summary;
        if (movement && movement->shots >= 3) {
            const auto& m = *movement;
            const auto percent = [&](std::size_t count) {
                return std::format("{:.0f}%", 100.0 * count / m.shots);
            };
            const auto average = [](const MovementFeedback::Samples& samples) {
                return samples.count
                    ? std::format("{:.0f} ms", 1000.0 * samples.total_seconds / samples.count)
                    : std::string("-");
            };
            const auto row = [&](const char* label, const std::string& value) {
                return std::format("<div class='result-metric'><strong>{}</strong><span class='es-muted'>{}</span></div>",
                                   value, t(label));
            };
            summary = std::format("<div class='records-section'><h2>{}</h2><div class='result-metrics'>", t("Movement"));
            summary += row("Clean shots", std::format("{} ({}/{})", percent(m.clean_shots), m.clean_shots, m.shots));
            summary += row("Deadzone shots", std::format("{} ({})", percent(m.deadzone_shots), m.deadzone_shots));
            summary += row("Crouch shots", percent(m.crouch_shots));
            summary += row("Average strafe", average(m.strafes));
            summary += row("Average burst", average(m.bursts));
            summary += row("Key overlaps", std::format("{}", m.overlaps));
            summary += "</div></div>";
        }
        auto preaim = result.preaim_summary;
        if (Menus::lobby_capture_view() == "preaim-result")
            preaim = av::client::PreaimSummary{78, 75.0, 85, 12};
        if (preaim) {
            const auto row = [&](const char* label, const std::string& value) {
                return std::format("<div class='result-metric'><strong>{}</strong><span class='es-muted'>{}</span></div>",
                                   value, t(label));
            };
            summary += std::format("<div class='records-section'><h2>{}</h2><div class='result-metrics'>", t("Pre-aim"));
            summary += row("Score", std::format("{}/100", preaim->score));
            if (preaim->placement) {
                summary += row("First-sight placement", std::format("{:.0f}/100", *preaim->placement));
                summary += row("Counted encounters", std::format("{}", preaim->counted));
            }
            if (preaim->height)
                summary += row("Head height", std::format("{}%", *preaim->height));
            summary += "</div></div>";
        }
        set_text(document_, "movement-summary", summary);
    }
}

void PlayerScreens::submit_workshop_score(const WorkshopOrigin& origin, const av::sim::DrillResult& result, std::shared_ptr<const av::client::DrillRecording> recording)
{
    if (!workshop_score_identity_current(workshop_session_, origin.account_id)) return;
    if (workshop_submissions_.size() >= 16) {
        av::log(av::LogLevel::warning, "Workshop score submission queue is full");
        return;
    }
    auto payload = av::workshop::score_payload(result);
    if (!payload) return;
    if (workshop_score_cache_ && workshop_score_cache_->token == workshop_session_->token &&
        workshop_score_cache_->account == origin.account_id && workshop_score_cache_->code == origin.code &&
        av::workshop::score_already_held(workshop_score_cache_->response, *payload,
            std::chrono::steady_clock::now() - workshop_score_cache_->started)) return;
    try {
        const auto started = std::chrono::steady_clock::now();
        workshop_submissions_.push_back({std::async(std::launch::async,
            [session = *workshop_session_, origin, payload = std::move(*payload)] {
                return av::workshop::submit_verified_score(session, origin.account_id, origin.code, origin.published, payload, origin.builtin);
            }), started, workshop_session_->token, origin.account_id, origin.code, workshop_score_generation_, std::move(recording)});
    } catch (...) { av::log(av::LogLevel::warning, "Workshop score submission could not start"); }
}

MenuAction PlayerScreens::draw(const av::D3D11Renderer& renderer, Screen screen, bool escape,
                               double fov, bool reflex_available, float combat_report_opacity)
{
    if (screen == Screen::drills || screen == Screen::results) {
        const auto width = renderer.width();
        if (home_width_ != width) {
            home_width_ = width;
            if (home_active_ || screen == Screen::results) update_ = true;
        }
        const int columns = width >= 1600 ? 4 : width >= 1200 ? 3 : width >= 960 ? 2 : 1;
        if (drill_columns_ != columns) {
            drill_columns_ = columns;
            update_ = true;
        }
    }
    if (screen == Screen::buy_menu) {
        const std::array<unsigned, 2> size{renderer.width(), renderer.height()};
        if (size != buy_size_ || !buy_menu_drawn_ ||
            !(*buy_menu_drawn_ == menus_.buy_state())) {
            buy_size_ = size;
            update_ = true;
        }
    }
    const bool anti_lag_available = menus_.amd_anti_lag_available();
    if (std::abs(fov_ - fov) > 1e-6 || reflex_available_ != reflex_available ||
        amd_anti_lag_available_ != anti_lag_available) {
        fov_ = fov;
        reflex_available_ = reflex_available;
        amd_anti_lag_available_ = anti_lag_available;
        if (screen == Screen::settings) {
            update_ = true;
        }
    }
    auto& context = ui_.context();
    if (screen_ == Screen::creator && screen != Screen::creator) {
        clear_workshop_publish();
        workshop_publish_status_.clear();
        workshop_play_stale_ = true;
    }
    if (escape && screen == screen_ && dismiss_menu_select()) escape = false;
    if (escape && screen == Screen::drills && screen_ == screen && home_chat_open_ &&
        !import_.document && document_ && !document_->IsClassSet("updates-open")) {
        auto* panel = document_->GetElementById("home-global-chat");
        auto* focus = ui_.context().GetFocusElement();
        if (home_chat_people_ || home_chat_selected_.action != ChatAction::none) {
            home_chat_people_ = false;
            home_chat_selected_ = {};
            home_chat_focus_ = true;
            escape = false;
        } else {
            for (auto* node = focus; node; node = node->GetParentNode()) {
                if (node != panel) continue;
                set_home_chat_open(false, true);
                escape = false;
                break;
            }
        }
    }
    if (screen == Screen::creator && escape) workshop_play_stale_ = true;
    apply_theme();
    // Every open reloads the document so the opening animation plays again.
    const bool reopened = screen == Screen::buy_menu && buy_open_seen_ != menus_.buy_opens();
    if (!document_ || screen != screen_ || reopened) {
        if (home_chat_open_ && (!document_ || screen != screen_)) set_home_chat_open(false);
        buy_open_seen_ = menus_.buy_opens();
        // dp is context wide and only the buy menu scales it.
        if (screen != Screen::buy_menu) context.SetDensityIndependentPixelRatio(1.f);
        if (screen_ == Screen::drills && screen != Screen::drills) {
            lobby_motion_reset();
            workshop_play_stale_ = true;
        }
        close_import_wizard();
        creator_fly_keys_ = 0;
        creator_fly_last_ = {};
        creator_camera_drag_ = -1;
        if (document_) {
            // Closing a document blurs its focused input. Never apply an old
            // field to a new menu selection during programmatic teardown.
            document_->RemoveEventListener("blur", this, true);
            document_->Close();
        }
        if (screen != screen_) {
            xh_local_loaded_ = false;
            xh_pro_open_ = false;
        }
        screen_ = screen;
        drawn_player_menu_.reset();
        if (screen == Screen::settings && Menus::lobby_capture_view() == "openvaim-import") {
            openvaim_import_open_ = true;
            auto& preview = openvaim_preview_.emplace();
            preview.found = true;
            preview.settings["sensitivity"] = 0.35;
            preview.settings["dpi"] = 800;
            preview.ui["skins"]["Vandal"] = "Default";
            preview.playlists.push_back(nlohmann::json::object());
            preview.runs.push_back(nlohmann::json::object());
            preview.runs_skipped = 2;
            preview.drafts.push_back(nlohmann::json::object());
            preview.drafts.push_back(nlohmann::json::object());
            preview.drafts_skipped = 1;
            preview.history = nlohmann::json::array({nlohmann::json::object(), nlohmann::json::object(), nlohmann::json::object()});
            preview.history_skipped = 1;
        }
        if (screen == Screen::drills || screen == Screen::results) lobby_update_runs_cache_ = true;
        if (screen == Screen::drills) {
            if (playlist_running_ && !playlist_paused_) {
                // A failed load returns here before a new result exists.
                playlist_paused_ = true;
                lobby_picks_.map = "Playlists";
                playlist_selected_ = playlist_run_id_;
            }
        }
        if (screen == Screen::results && Menus::lobby_capture_view() == "playlist-result") {
            if (!lobby_state_loaded_) {
                lobby_load_state();
            }
            playlist_running_ = true;
            playlist_auto_ = true;
            playlist_recorded_ = false;
            playlist_card_hidden_ = false;
            if (!playlists_.empty() && !playlists_.front().items.empty()) {
                playlist_queue_ = playlists_.front().items;
            } else {
                playlist_queue_ = {{"36afa3da2e3134c5", 2}, {"becafa3cd2560b03", 1}};
            }
            playlist_scores_.assign(playlist_queue_.size(), {});
            playlist_index_ = 0;
            playlist_round_ = 0;
        }
        standings_names_.clear();
        home_chat_names_.clear();
        document_ = context.LoadDocument(document_name(screen));
        if (!document_) {
            throw std::runtime_error("Could not load AimVal's RmlUi screen");
        }
        apply_title_brand(ui_, document_->GetElementById("title-brand"), title_build_version());
        install_menu_header();
        if (screen == Screen::settings && (menus_.match_settings() || menus_.return_to_ == Screen::pause)) {
            install_menu_backdrop();
        }
        if (screen == Screen::creator && std::exchange(open_workshop_from_header_, false)) {
            handle_creator_action("creator-workshop", document_->QuerySelector("[action=nav-workshop]"));
        }
        if (screen == Screen::drills) {
            lobby_boards_.clear();
            lobby_board_status_.clear();
            workshop_account_dir_.reset();
            initialize_duel_panel();
            if (home_active_ && Menus::lobby_capture_view().empty()) menus_.refresh_duel_panel();
        }
        if (screen == Screen::servers)
            static_cast<Rml::ElementFormControl*>(document_->GetElementById("directory-code"))
                ->SetValue(menus_.selected_code_);
        document_->AddEventListener("click", this);
        document_->AddEventListener("keydown", this);
        document_->AddEventListener("change", this);
        document_->AddEventListener("blur", this, true);
        creator_hunter_dragging_ = false;
        if (screen == Screen::collection) {
            for (const char* event : {"mousedown", "mouseup", "mousemove", "mousescroll", "dblclick"})
                document_->AddEventListener(event, this, true);
            if (menus_.path_.empty() || (menus_.match_collection() && std::getenv("AIMVAL_TEST_MATCH_COLLECTION")))
                seed_collection_capture();
            const auto& capture_view = Menus::lobby_capture_view();
            if (capture_view == "buddies-anonymous" || capture_view == "buddies-locked" || capture_view == "buddies-earned") {
                collection_tab_ = "buddies";
                collection_buddy_weapon_ = "vandal";
                collection_preview_id_ = capture_view == "buddies-earned" ? "radiant" : "aimval";
                menus_.ui_prefs_.buddy_selections = nlohmann::json::object();
                workshop_session_.reset();
                if (capture_view != "buddies-anonymous") {
                    workshop_session_ = av::workshop::WorkshopSession{"offline-fixture", "Capture player", "", "fixture-player"};
                    if (capture_view == "buddies-earned") {
                        workshop_session_->buddies = {{"immortal", 2, 1}, {"radiant", 1, 1}};
                        av::workshop::equip_buddy(*workshop_session_, menus_.ui_prefs_.buddy_selections, "vandal", "radiant", false);
                    }
                }
            }
        }
        if (screen == Screen::creator) {
            const auto& capture_view = Menus::lobby_capture_view();
            if (capture_view == "creator-detailed") {
                if (!creator_loaded_) creator_load();
                creator_["place"] = "ascent";
                creator_detailed_ = true;
            }
            const bool ranked_fixture = capture_view == "workshop-ranked" || capture_view == "workshop-anonymous" || capture_view == "workshop-publish";
            if (capture_view == "workshop" || capture_view == "workshop-week" || capture_view == "workshop-scores" || ranked_fixture) {
                if (!creator_loaded_) creator_load();
                workshop_open_ = true;
                creator_status_ = "Workshop failed: Offline.";
                if (capture_view == "workshop-week") {
                    std::promise<nlohmann::json> fixture;
                    workshop_catalog_ = fixture.get_future();
                    nlohmann::json item = {{"shareCode", "0123456789abcdef"}, {"title", "Weekly practice"}, {"ranked", true}, {"likes", 7}, {"playersWeek", 12}};
                    fixture.set_value({{"page", 1}, {"pageSize", 20}, {"total", 4},
                        {"items", {item,
                            {{"shareCode", "1111111111111111"}, {"title", "Coach practice one"}, {"authorName", "Lee & Co"}, {"mapId", "ascent"}, {"coach", true}, {"ranked", true}},
                            {{"shareCode", "2222222222222222"}, {"title", "Coach practice two"}, {"authorName", "Lee & Co"}, {"mapId", "bind"}, {"coach", true}, {"ranked", true}},
                            {{"shareCode", "3333333333333333"}, {"title", "Community practice"}, {"authorName", "Player"}, {"mapId", "haven"}, {"ranked", true}}}}, {"drillOfWeek", item}});
                }
                if (ranked_fixture) {
                    workshop_ranked_ = true;
                    workshop_sort_ = av::workshop::CatalogSort::weekly;
                    if (capture_view != "workshop-anonymous")
                        workshop_session_ = av::workshop::WorkshopSession{"offline-fixture", "Capture player", "", "fixture-player"};
                    else
                        workshop_session_.reset();
                    std::promise<nlohmann::json> fixture;
                    workshop_catalog_ = fixture.get_future();
                    fixture.set_value({{"page", 1}, {"pageSize", 20}, {"total", 2},
                        {"items", {{{"shareCode", "0123456789abcdef"}, {"title", "Ranked practice"}, {"authorName", "Lee & Co"}, {"mapId", "ascent"}, {"ranked", true}, {"coach", true}, {"liked", true}, {"likes", 7}},
                                   {{"shareCode", "fedcba9876543210"}, {"title", "Fresh practice"}, {"ranked", false}, {"liked", false}, {"likes", 0}}}},
                        {"boards", {{"0123456789abcdef", {{"players", 12}, {"leader", {{"name", "Ace & Co"}, {"score", 1250}}}}}}}});
                    if (capture_view == "workshop-publish") {
                        workshop_publish_confirm_ = true;
                        workshop_publish_draft_ = {{"item", {{"name", "Practice & Aim"}}}};
                    }
                }
                if (capture_view == "workshop-scores") {
                    workshop_session_ = av::workshop::WorkshopSession{"offline-fixture", "Capture player", "", "fixture-player"};
                    workshop_scores_open_ = true;
                    workshop_scores_code_ = "0123456789abcdef";
                    std::promise<nlohmann::json> fixture;
                    workshop_scores_.emplace_back(++workshop_scores_generation_, fixture.get_future());
                    nlohmann::json season = {{"index", 3}, {"endsAt", "2026-12-25T00:00:00Z"}, {"minPlayers", 30}, {"playerCount", 34},
                        {"best", {{"rank", 34}, {"score", 700}, {"seconds", 65.0}}},
                        {"top", {{{"rank", 1}, {"name", "Ace"}, {"score", 1250}, {"seconds", 42.15}}}}};
                    nlohmann::json board = {{"playerCount", 34}, {"best", {{"rank", 34}, {"score", 700}, {"seconds", 65.0}}},
                        {"top", {{{"rank", 1}, {"run", true}, {"name", "Ace"}, {"score", 1250}, {"seconds", 42.15}, {"accuracy", 0.94}},
                                 {{"rank", 2}, {"run", false}, {"name", "LongerPlayerName"}, {"score", 980}, {"seconds", 53.27}, {"accuracy", 0.86}}}},
                        {"season", season}};
                    fixture.set_value(board);
                }
            }
            document_->AddEventListener("dragstart", this);
            document_->AddEventListener("drag", this);
            document_->AddEventListener("dragend", this);
            document_->AddEventListener("mousedown", this);
            document_->AddEventListener("mouseup", this);
            document_->AddEventListener("mousemove", this);
            document_->AddEventListener("mousescroll", this);
            document_->AddEventListener("keyup", this);
        }
        if (screen == Screen::buy_menu) {
            document_->AddEventListener("mouseover", this);
            buy_menu_drawn_.reset();
            buy_hover_.clear();
            buy_sound_ = {};
        }
        if (screen == Screen::drills) {
            document_->AddEventListener("mouseover", this);
            document_->AddEventListener("mouseout", this);
            document_->AddEventListener("focus", this);
            if (auto* input = document_->GetElementById("ml-search-input")) {
                // Capture only inside the search control, before a text field
                // consumes the arrows or turns Enter into a change event.
                input->GetParentNode()->AddEventListener("keydown", this, true);
            }
            document_->AddEventListener("dragstart", this);
            document_->AddEventListener("dragend", this);
        }
        document_->Show();
        if (screen == Screen::loading || screen == Screen::connecting) {
            loading_motion_started_ = false;
            loading_destination_.clear();
            loading_started_at_ = {};
            ++loading_plan_serial_;
            loading_plan_key_.clear();
            loading_plan_art_.clear();
            loading_plan_bots_ = 0;
            loading_plan_starts_ = 0;
        }
        document_->AddEventListener("keydown", this, true);
        apply_motion_classes(document_,
                             menus_.settings_.interface_mode == InterfaceMode::performance);
        if (screen == Screen::agent_picker) {
            document_->SetClass("ap-match", true);
            agent_focus_ = 0;
            for (size_t i = 0; i < catalog_.agents.size(); ++i) {
                if (catalog_.agents[i].id == menus_.ui_prefs_.agent) {
                    agent_focus_ = int(i);
                    break;
                }
            }
        }
        update_ = true;
        error_.clear();
        if (screen == Screen::drills) {
            lobby_nav_fade_pending_ = true;
        }
    }
    const bool check_replay = screen == Screen::results && Menus::lobby_capture_view() == "replay" && !replay_capture_checked_;
    if (check_replay) {
        replay_capture_checked_ = true;
        auto require = [](bool condition, const char* message) {
            if (!condition) throw std::runtime_error(message);
        };
        auto* play = document_->GetElementById("replay-play");
        auto* speed = document_->GetElementById("replay-speed");
        auto* seek = document_->GetElementById("replay-seek");
        auto* close = document_->QuerySelector("[action=replay-close]");
        auto* open = document_->GetElementById("replay-open");
        require(play && speed && seek && close && open && menus_.replay_open_, "Replay capture: missing controls or closed replay");
        require(menus_.replay_speed_ == 1, "Replay capture: initial speed failed");
        handle_click(speed);
        require(menus_.replay_speed_ == 2, "Replay capture: 2x speed failed");
        handle_click(speed);
        require(menus_.replay_speed_ == 0.5, "Replay capture: 0.5x speed failed");
        handle_click(speed);
        require(menus_.replay_speed_ == 1, "Replay capture: restore speed failed");
        handle_click(play);
        require(menus_.practice_playback_.playing(), "Replay capture: play failed");
        handle_click(play);
        require(!menus_.practice_playback_.playing(), "Replay capture: pause failed");
        Rml::Dictionary parameters;
        parameters["value"] = 250.f;
        seek->DispatchEvent(Rml::EventId::Change, parameters);
        require(std::abs(menus_.practice_playback_.progress(menus_.practice_timeline_) - 0.25) < 0.001, "Replay capture: seek failed");
        parameters["value"] = 500.f;
        seek->DispatchEvent(Rml::EventId::Change, parameters);
        require(std::abs(menus_.practice_playback_.progress(menus_.practice_timeline_) - 0.5) < 0.001, "Replay capture: restore seek failed");
        handle_click(close);
        require(!menus_.replay_open_, "Replay capture: close failed");
        handle_click(open);
        require(menus_.replay_open_, "Replay capture: reopen failed");
        escape = true;
    }
    if (escape && screen == Screen::results && menus_.replay_open_) {
        close_replay();
        escape = false;
    }
    if (check_replay) {
        if (menus_.replay_open_ || escape) throw std::runtime_error("Replay capture: escape failed");
        handle_click(document_->GetElementById("replay-open"));
        if (!menus_.replay_open_ || menus_.practice_playback_.playing()) throw std::runtime_error("Replay capture: final reopen failed");
    }
    if (escape && import_.document) {
        close_import_wizard();
        escape = false;
    }
    if (escape && document_->IsClassSet("updates-open")) {
        document_->SetClass("updates-open", false);
        escape = false;
    }
    if (escape) {
        auto* focused = context.GetFocusElement();
        Rml::Element* active_input =
            (focused && focused->GetTagName() == "input") ? focused : nullptr;
        if (!active_input && !num_edit_field_.empty()) {
            active_input = document_->GetElementById("active-num-input");
        }
        if (active_input || !num_edit_field_.empty()) {
            if (active_input) {
                handle_input_commit(active_input, false);
                if (active_input->GetParentNode()) {
                    suppress_blur_commit_ = true;
                    active_input->Blur();
                    suppress_blur_commit_ = false;
                }
            } else {
                num_edit_field_.clear();
                update_ = true;
            }
            escape = false;
        }
    }
    if (workshop_score_cache_ && (!workshop_score_identity_current(workshop_session_, workshop_score_cache_->account) ||
        workshop_session_->token != workshop_score_cache_->token)) workshop_score_cache_.reset();
    for (auto it = workshop_uploads_.begin(); it != workshop_uploads_.end();) {
        if (it->wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++it; continue; }
        try { it->get(); } catch (...) { av::log(av::LogLevel::warning, "Workshop run upload failed"); }
        it = workshop_uploads_.erase(it);
    }
    for (auto it = workshop_submissions_.begin(); it != workshop_submissions_.end();) {
        if (it->response.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++it; continue; }
        try {
            auto response = it->response.get();
            auto ticket = consume_workshop_ticket(response);
            if (it->generation == workshop_score_generation_ && workshop_score_identity_current(workshop_session_, it->account) &&
                workshop_session_->token == it->token) {
                if (menus_.settings_.share_ranked_replays && it->recording && ticket && workshop_uploads_.size() < 16) {
                    try {
                        workshop_uploads_.reserve(16);
                        workshop_uploads_.push_back(std::async(std::launch::async,
                            [session = *workshop_session_, code = it->code, ticket = std::move(*ticket), recording = it->recording] {
                                const auto data = recording->dump(av::workshop::expanded_limit);
                                if (!data) throw std::runtime_error("Invalid Workshop recording");
                                av::workshop::upload_run(session, code, ticket, *data, recording->dash_dodge());
                            }));
                    } catch (...) { av::log(av::LogLevel::warning, "Workshop run upload could not start"); }
                }
                lobby_boards_.erase(it->code);
                update_ = true;
                workshop_score_cache_ = WorkshopScoreCache{std::move(response), it->started, it->token, it->account, it->code};
            }
        } catch (...) { av::log(av::LogLevel::warning, "Workshop score submission failed"); }
        it = workshop_submissions_.erase(it);
    }
    if (workshop_play_.valid() && workshop_play_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const bool from_home = std::exchange(workshop_play_from_home_, false);
        const bool from_drills = screen == Screen::drills && (from_home ? home_active_
            : !home_active_ && menus_.replay_return == Screen::drills);
        const bool current = workshop_play_current(workshop_play_stale_, screen == Screen::creator || from_drills, workshop_open_ || from_drills,
            action_ == MenuAction::none, workshop_play_token_,
            workshop_session_ ? workshop_session_->token : std::string{});
        try {
            auto origin = workshop_play_.get();
            if (current) {
                const bool replay = origin.replay != nullptr;
                WorkshopRun run{origin.code, origin.ranked};
                if (!menus_.select_workshop_drill(std::move(origin))) {
                    if (from_home) menus_.error("Could not play this drill. Please try again.");
                    else (from_drills ? lobby_board_status_ : creator_status_) = "Could not play this drill. Please try again.";
                } else if (replay) {
                    lobby_board_status_.clear();
                    action_ = MenuAction::start;
                } else {
                    workshop_run_ = std::move(run);
                    lobby_scene_cache_.erase(workshop_run_->code);
                    open_drill_page();
                }
            }
        } catch (const std::exception& error) {
            if (current && from_home) menus_.error(std::string("Could not play drill: ") + error.what());
            else if (current) (from_drills ? lobby_board_status_ : creator_status_) = std::string(from_drills ? "Could not play the replay: " : "Could not play drill: ") + error.what();
        }
        workshop_play_token_.clear();
        workshop_play_code_.clear();
        if (!current && workshop_play_stale_ && screen == Screen::creator && workshop_open_)
            creator_status_ = "Request cancelled. Please try again.";
        update_ = true;
    }
    if (creator_download_.valid() && creator_download_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            creator_download_.get();
            menus_.refresh_creator_drills();
            if (coach_download_) {
                if (coach_download_->profile != lobby_data_dir() || coach_download_->folder != creator_folder())
                    throw std::runtime_error("Profile changed during download");
                if (!lobby_state_loaded_) lobby_load_state();
                const auto playlist = av::sim::coach_playlist(playlists_, coach_download_->coach, coach_download_->codes);
                if (!playlist) throw std::runtime_error("Invalid coach playlist");
                if (std::ranges::find(playlists_, playlist->id, &av::sim::Playlist::id) == playlists_.end()) {
                    auto updated = playlists_;
                    updated.push_back(*playlist);
                    av::sim::save_playlists(lobby_data_dir() / "es-playlists-v1.json", updated);
                    playlists_ = std::move(updated);
                    lobby_playlists_.count = static_cast<int>(playlists_.size());
                }
                creator_status_ = "Playlist downloaded.";
            } else {
                creator_status_ = "Drill downloaded.";
            }
        } catch (const std::exception& error) {
            creator_status_ = std::string("Download failed: ") + error.what();
        }
        coach_download_.reset();
        update_ = true;
    }
    if (const bool signed_in = menus_.account_signed_in(); std::exchange(header_signed_in_, signed_in) != signed_in) {
        set_text(document_, "lab-profile-label", signed_in ? markup(menus_.account_profile_.effective_name()) : t("Discord sign in"));
        update_ = true;
    }
    if (screen == Screen::drills) {
        const auto ready = [](const auto& request) {
            return request.valid() && request.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        };
        if (home_active_ && ready(home_catalog_)) update_ = true;
        if (ready(workshop_sign_in_) || ready(workshop_identity_) || ready(lobby_board_request_)) update_ = true;
        if (std::chrono::steady_clock::now() >= lobby_board_due_ && GetForegroundWindow() == static_cast<HWND>(menus_.window_)) update_ = true;
    }
    if (screen == Screen::creator && workshop_open_ && workshop_catalog_.valid() &&
        workshop_catalog_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) update_ = true;
    if (screen == Screen::creator && workshop_sign_in_.valid() &&
        workshop_sign_in_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) update_ = true;
    if (screen == Screen::creator && workshop_logout_.valid() &&
        workshop_logout_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) update_ = true;
    if (screen == Screen::creator && workshop_identity_.valid() &&
        workshop_identity_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) update_ = true;
    if (screen == Screen::creator && workshop_like_.valid() &&
        workshop_like_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) update_ = true;
    if (screen == Screen::creator && workshop_publish_.valid() &&
        workshop_publish_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) update_ = true;
    if (screen == Screen::creator) for (auto& request : workshop_scores_)
        if (request.second.wait_for(std::chrono::seconds(0)) == std::future_status::ready) update_ = true;
    if (std::exchange(labels_changed, false)) {
        translate_labels(*document_, i18n_);
        add_button_icons(*document_);
    }
    if (!creator_hunter_dragging_ && std::exchange(update_, false)) {
        update_content();
        labels_changed = true;
    }
    if (screen == Screen::pause) {
        const bool practice = menus_.practice_selection_.has_value();
        document_->GetElementById("btn-practice-save")->SetProperty("display",
            practice && !menus_.path_.empty() ? "block" : "none");
        auto* finish = document_->GetElementById("btn-finish");
        if (practice) finish->SetProperty("display", "none");
        else finish->RemoveProperty("display");
        document_->GetElementById("practice-throws")->SetClass("hidden", !practice);
        document_->GetElementById("practice-find")->SetClass("hidden", !menus_.practice_can_find);
        document_->GetElementById("practice-found")->SetClass("hidden", !menus_.practice_has_result);
        document_->GetElementById("practice-save-found")->SetClass("hidden", menus_.path_.empty());
        set_text_if_changed(*document_->GetElementById("practice-hint"), markup(menus_.practice_hint));
    }
    if (screen == Screen::loading || screen == Screen::connecting) {
        tick_loading_motion();
    } else if (screen == Screen::drills && !home_active_ && !practice_active_) {
        // RmlUi still has the previous render timestamp during content preparation.
        update_lobby_motion(av::monotonic_ns() / 1e9);
    }
    if (screen == Screen::results) {
        const auto now = av::monotonic_ns();
        if (menus_.replay_open_ && menus_.replay_last_ns_ && now >= menus_.replay_last_ns_)
            menus_.practice_playback_.advance(menus_.practice_timeline_, (now - menus_.replay_last_ns_) / 1e9, menus_.replay_speed_);
        menus_.replay_last_ns_ = now;
        const auto& playback = menus_.practice_playback_;
        document_->GetElementById("replay-panel")->SetClass("is-hidden", !menus_.replay_open_);
        document_->GetElementById("replay-open")->SetClass("is-hidden", menus_.replay_open_ || menus_.practice_timeline_.samples().empty());
        if (menus_.replay_open_) {
            std::string markers;
            if (const auto* sample = playback.current_sample(menus_.practice_timeline_)) {
                const auto& bounds = menus_.practice_timeline_.bounds();
                const auto position = [](double value, double low, double high) {
                    return high > low ? 5.0 + 90.0 * (value - low) / (high - low) : 50.0;
                };
                const auto marker = [&](double x, double z, const char* kind) {
                    markers += std::format("<div class=\"replay-marker {}\" style=\"left: {:.2f}%; top: {:.2f}%;\"></div>",
                        kind, position(x, bounds.min_x, bounds.max_x), position(z, bounds.min_z, bounds.max_z));
                };
                marker(sample->x, sample->z, "replay-player");
                for (const auto& enemy : sample->enemies) marker(enemy.x, enemy.z, "replay-enemy");
            }
            set_text(document_, "replay-arena", markers);
        }
        set_text(document_, "replay-play", playback.playing() ? "Pause" : "Play");
        set_text(document_, "replay-speed", std::format("{}x", menus_.replay_speed_));
        const auto seconds = static_cast<int>(playback.elapsed());
        set_text(document_, "replay-time", std::format("{}:{:02}", seconds / 60, seconds % 60));
        auto* seek = static_cast<Rml::ElementFormControl*>(document_->GetElementById("replay-seek"));
        updating_replay_seek_ = true;
        seek->SetValue(std::format("{:.0f}", playback.progress(menus_.practice_timeline_) * 1000));
        updating_replay_seek_ = false;
    }
    if (!import_startup_done_ && screen == Screen::drills) {
        import_startup_done_ = true;
        const auto mode = Menus::startup_import();
        if (mode == StartupImport::new_player || mode == StartupImport::returning_player) {
            open_welcome(true, mode == StartupImport::new_player);
        } else if (mode == StartupImport::capture || mode == StartupImport::capture_preview) {
            open_import_wizard();
            if (mode == StartupImport::capture_preview) {
                import_.accounts = discover_valorant_accounts(valorant_config_root(), false);
                if (!import_.accounts.empty()) add_import_files(import_.accounts.front().files);
            }
        } else if (mode != StartupImport::off) {
            capture_welcome(mode);
        }
    }
    if (import_.closing) {
        close_import_wizard();
    } else if (std::exchange(import_.dirty, false)) {
        update_import_wizard();
    }
    const auto available_update = menus_.update_watcher.available();
    const bool updates_open = document_->IsClassSet("updates-open");
    if (updates_open) {
        set_text(document_, "updates-status", available_update
            ? "AimVal " + markup(*available_update) + " is available."
            : "AimVal is up to date.");
        set_text(document_, "updates-error", markup(menus_.error_));
        document_->GetElementById("updates-notes")->SetClass("hidden", available_update.has_value());
        auto* restart = document_->GetElementById("updates-restart");
        const bool disabled = !available_update;
        if (restart->HasAttribute("disabled") != disabled) {
            if (!disabled) restart->RemoveAttribute("disabled");
            else restart->SetAttribute("disabled", "");
        }
    }
    if (auto* toast = document_->GetElementById("update-toast")) {
        const bool visible = !updates_open && toast_visible(screen == Screen::drills || screen == Screen::duel_lobby,
            import_.document || playlist_delete_pending_ || playlist_editing_,
            menus_.dismissed_update, available_update);
        if (visible) set_text(document_, "update-toast-text",
                              "AIMVAL " + markup(*available_update) + " is available.");
        toast->SetClass("menu-toast-visible", visible);
    }
    if (auto* updates = document_->GetElementById("nav-updates")) {
        set_text_if_changed(*updates, available_update ? "Updates <span class='es-red'>●</span>" : "Updates");
        const auto title = available_update ? "AimVal " + *available_update + " is available" : "Updates";
        if (updates->GetAttribute<Rml::String>("title", "") != title)
            updates->SetAttribute("title", title);
    }
    // A manual advance or retry can queue a launch before this draw. The old
    // result must not be recorded against the next row while the action waits.
    if (screen == Screen::results && playlist_running_ && !playlist_paused_ &&
        action_ == MenuAction::none && !escape) update_playlist_results();
    if (screen == Screen::drills && std::exchange(update_duel_panel_, false)) {
        if (home_active_) update_home_rooms();
        else update_duel_panel();
    }
    if (screen == Screen::drills && home_active_) update_home_standings();
    if (screen == Screen::calibration) {
        update_calibration();
    }
    if (screen == Screen::drills && home_active_) {
        update_quick_status("home-quick-status");
        if (!document_->IsClassSet("updates-open")) update_home_social();
    } else if (screen == Screen::online) {
        update_host_controls();
        set_text(document_, "room-host-error",
            room_join_feedback_ ? "" : markup(menus_.error_));
        set_text(document_, "room-join-error",
            room_join_feedback_ ? markup(menus_.error_) : "");
    } else if (screen == Screen::servers) {
        update_quick_status("directory-quick-status");
    }
    if (error_ != menus_.error_) {
        error_ = menus_.error_;
        set_text(document_, "error", markup(error_));
    }
    if (escape) {
        if (screen == Screen::creator && workshop_open_) {
            if (workshop_scores_open_) { workshop_play_stale_ = true; workshop_scores_code_.clear(); workshop_scores_open_ = false; workshop_scores_pending_.clear(); ++workshop_scores_generation_; creator_status_.clear(); }
            else { clear_workshop_publish(); workshop_publish_status_.clear(); workshop_open_ = false; workshop_stale_ = true; }
            update_ = true;
        } else if (screen == Screen::server_agent_picker) {
            menus_.cancel_server_agent_picker();
        } else if (screen == Screen::pause || screen == Screen::agent_picker) {
            action_ = MenuAction::resume;
        } else if (screen == Screen::results) {
            if (!playlist_paused_) playlist_running_ = false;
            action_ = MenuAction::leave;
        } else if (screen == Screen::duel_summary) {
            menus_.close_duel_summary();
        } else if (screen == Screen::collection || screen == Screen::calibration) {
            auto* inspect = screen == Screen::collection ? document_->GetElementById("col-inspect") : nullptr;
            auto* options = screen == Screen::collection ? document_->GetElementById("col-weapon-options") : nullptr;
            if (inspect && !inspect->IsClassSet("hidden")) inspect->SetClass("hidden", true);
            else if (options && !options->IsClassSet("hidden")) {
                handle_collection_action("col-weapon-toggle", document_->GetElementById("collection-weapon"));
            }
            else if (screen == Screen::collection) back_from_collection();
            else menus_.set_screen(Screen::drills);
        } else if (screen == Screen::online) {
            if (menus_.quick_host_active()) menus_.cancel_quick_host();
            else if (!menus_.connecting && !menus_.party_busy && menus_.party_command.is_null()) {
                menus_.error({});
                menus_.set_screen(Screen::drills);
            }
        } else if (screen == Screen::creator) {
            auto* options = document_->GetElementById("creator-place-options");
            if (options && options->IsVisible()) {
                handle_creator_action("creator-place-toggle", document_->GetElementById("creator-place-choice"));
            } else if (!menus_.connecting && !menus_.party_busy) menus_.set_screen(Screen::drills);
        } else if (screen == Screen::servers) {
            menus_.server_back();
        } else if (screen == Screen::duel_lobby) {
            menus_.duel_lobby_action("leave");
        } else if (screen == Screen::duel_setups) {
            if (!menus_.connecting) menus_.set_screen(Screen::creator);
        } else if (screen == Screen::settings) {
            if (close_crosshair_picker()) {
                escape = false;
            } else if (openvaim_import_open_) {
                handle_settings_action("ov-cancel", document_->GetElementById("ov-close"));
                update_ = true;
            } else {
                menus_.return_from_settings();
            }
        } else if (screen == Screen::drills) {
            if (home_active_ && menus_.quick_host_active()) menus_.cancel_quick_host();
            else dismiss_lobby_overlay();
        }
    }
    if (screen == Screen::match_overlay) {
        const auto controls = menus_.match_controls();
        if (!controls.host || controls.available_maps.empty()) menus_.host_map_picker_open_ = false;
        const bool host_picker_open = menus_.host_map_picker_open_;
        document_->GetElementById("match-overlay-panel")->SetClass("hidden", host_picker_open);
        document_->GetElementById("host-map-picker")->SetClass("hidden", !host_picker_open);
        auto* host_map_button = document_->GetElementById("btn-host-map");
        if (controls.available_maps.empty()) host_map_button->SetAttribute("disabled", "");
        else host_map_button->RemoveAttribute("disabled");
        if (host_picker_open) {
            std::string rows;
            for (const auto& id : controls.available_maps) {
                rows += std::format("<button action='host-map-select' map='{}' class='es-control'>{}</button>",
                                    markup(id), markup(menus_.map_name(id)));
            }
            auto* list = document_->GetElementById("host-map-list");
            if (list->GetAttribute<Rml::String>("map-rows", {}) != rows) {
                list->SetAttribute("map-rows", rows);
                list->SetInnerRML(rows);
            }
        }
        document_->GetElementById("btn-overlay-spectate")->SetProperty(
            "display", controls.can_spectate ? "inline-block" : "none");
        set_text(document_, "btn-overlay-spectate", t(controls.spectating ? "Play" : "Spectate"));
        auto* scene = document_->GetElementById("overlay-scene");
        scene->SetProperty("display", controls.duel ? "flex" : "none");
        auto* map_controls = document_->GetElementById("overlay-map-controls");
        const bool show_map_picker = controls.map_picker;
        document_->GetElementById("match-overlay-panel")->SetClass(
            "plain-match", !controls.duel && !controls.host && !show_map_picker);
        std::string art_map = controls.map;
        std::string scene_line = controls.map.empty() ? std::string{} : t(menus_.map_name(controls.map));
        if (controls.scene && controls.scene_limit) {
            scene_line += std::format(" &#183; {} {} / {}", t("Scene"), controls.scene, controls.scene_limit);
        }
        set_text(document_, "overlay-scene-line", scene_line);
        map_controls->SetProperty("display", show_map_picker ? "flex" : "none");
        if (show_map_picker) {
            auto* maps = static_cast<Rml::ElementFormControlSelect*>(
                document_->GetElementById("overlay-map"));
            auto* switch_btn = document_->GetElementById("btn-overlay-map");
            std::string key = controls.map;
            for (const auto& map : controls.available_maps) key += ":" + map;
            if (maps->GetAttribute<Rml::String>("current-map", "-") != key) {
                maps->SetAttribute("current-map", key);
                maps->RemoveAll();
                const auto label = controls.map.empty()
                    ? std::string("Arena") : menus_.map_name(controls.map);
                const auto add_map = [&](const std::string& map, std::string_view text) {
                    const int row = maps->Add(markup(text), map);
                    if (auto* option = maps->GetOption(row)) update_pause_map_art(*option, map);
                };
                add_map(controls.map, label);
                for (const auto& id : controls.available_maps) {
                    if (id != controls.map) add_map(id, menus_.map_name(id));
                }
                maps->SetValue(controls.map);
            }
            if (!maps->GetValue().empty()) art_map = maps->GetValue();
            if (art_map == controls.map) switch_btn->SetAttribute("disabled", "");
            else switch_btn->RemoveAttribute("disabled");
            update_pause_map_art(*document_->GetElementById("overlay-map-art"), art_map);
        }
        auto* host = document_->GetElementById("overlay-host");
        const bool practice = !controls.practice_code.empty();
        host->SetProperty("display", controls.host && !practice ? "flex" : "none");
        set_text(document_, "match-overlay-title", t(practice ? "Practice" : "Match"));
        document_->GetElementById("overlay-practice")->SetClass("hidden", !practice);
        if (practice) {
            set_text(document_, "overlay-practice-code", std::format("{} {}", t("Copy code"), controls.practice_code));
            auto* agents = static_cast<Rml::ElementFormControlSelect*>(
                document_->GetElementById("overlay-practice-agent"));
            const auto mask = agents->GetAttribute<int>("agent-mask", -1);
            if (mask != controls.practice_agents) {
                agents->SetAttribute("agent-mask", controls.practice_agents);
                agents->RemoveAll();
                if (controls.practice_agents) {
                    for (const auto& agent : duel_agents) agents->Add(markup(agent.name), agent.id);
                    agents->SetValue(controls.practice_agent);
                }
            }
        }
        if (controls.host) {
            set_text(document_, "overlay-pause", controls.paused ? "Resume match" : "Pause match");
        }
        auto* status = document_->GetElementById("overlay-status");
        set_text(document_, "overlay-status", controls.status.empty()
            ? t(controls.paused ? "Paused" : "Round active") : markup(controls.status));
    }
    if (screen == Screen::online_hud && drawn_player_menu_ != menus_.player_menu) {
        const auto& menu = menus_.player_menu;
        if (auto* panel = document_->GetElementById("player-menu")) {
            panel->SetProperty("display", menu.name.empty() ? "none" : "block");
            if (!menu.name.empty()) {
                panel->SetProperty("left", std::format("{}px", menu.x));
                panel->SetProperty("top", std::format("{}px", menu.y));
                panel->SetProperty("width", std::format("{}px", menu.width));
                const auto row = [&](const std::string& label, const char* style) {
                    return std::format("<div class='{}' style='height:{}px'>{}</div>",
                                       style, menu.height, markup(label));
                };
                auto html = row(menu.name, "es-line es-soft");
                for (int i = 0; i < int(menu.rows.size()); ++i)
                    html += row(menu.rows[i], i == menu.hover ? "es-red-wash" : "es-text");
                set_text(document_, "player-menu", html);
            }
        }
        drawn_player_menu_ = menu;
    }
    if (screen == Screen::combat_report) {
        if (auto* panel = document_->GetElementById("combat-report-panel"))
            panel->SetProperty("opacity", std::format("{:.3f}", combat_report_opacity));
    }
    auto* target = renderer.target();
    renderer.context()->OMSetRenderTargets(1, &target, nullptr);
    if (screen == Screen::creator) {
        layout_creator_map();
        position_creator_hunter_line();
        draw_creator_detailed(renderer);
        renderer.context()->OMSetRenderTargets(1, &target, nullptr);
    }
    if (screen == Screen::collection) {
        ui_.render(int(renderer.width()), int(renderer.height()), [&] { draw_collection_preview(renderer); });
        if (menus_.match_collection()) {
            auto* strip = document_->GetElementById("col-tiles");
            const float top = strip->GetAbsoluteOffset(Rml::BoxArea::Content).y;
            const float bottom = top + strip->GetClientHeight();
            Rml::ElementList pending;
            strip->QuerySelectorAll(pending, "[data-collection-art]");
            for (auto* image : pending) {
                const float y = image->GetAbsoluteOffset(Rml::BoxArea::Border).y;
                if (y >= bottom || y + image->GetOffsetHeight() <= top) continue;
                // RmlUi decodes the image on the next render, so admit one visible tile per frame.
                const auto path = image->GetAttribute<Rml::String>("data-collection-art", "");
                image->SetProperty("decorator", std::format("image({} contain)", path));
                image->RemoveAttribute("data-collection-art");
                break;
            }
        }
    } else {
        ui_.render(int(renderer.width()), int(renderer.height()));
    }
    if (screen == Screen::servers && menus_.account_.page == DuelAccount::Page::standings) {
        update_standings_avatars();
        animate_names(*document_->GetElementById("server-list"), standings_names_);
    }
    if (screen == Screen::drills && home_active_ && home_chat_open_) {
        if (std::exchange(home_chat_focus_, false)) document_->GetElementById("home-chat-input")->Focus();
        animate_names(*document_->GetElementById("home-chat-log"), home_chat_names_);
        if (std::exchange(home_chat_scroll_after_layout_, false)) {
            auto* log = document_->GetElementById("home-chat-log");
            log->SetScrollTop(home_chat_scroll_.value_or(log->GetScrollHeight()));
        }
    }
    menu_select_.position_shadow();
    if (screen == Screen::drills || screen == Screen::results) {
        Rml::ElementList captions;
        document_->QuerySelectorAll(captions, ".home-drill-copy strong, .home-standing-copy strong, .home-tile-copy strong");
        for (auto* caption : captions) fit_menu_label(*caption);
    }
    if (screen == Screen::drills && home_active_ && Menus::lobby_capture_view() == "home" &&
        menus_.path_.empty() && std::getenv("AIMVAL_TEST_HOME_EMPTY")) {
        static bool tested{};
        if (!std::exchange(tested, true)) check_home_empty_shelves();
    }
    if (screen == Screen::results && std::getenv("AIMVAL_TEST_RESULTS_PICK")) {
        static bool tested{};
        if (!std::exchange(tested, true)) check_results_pick();
    }
    if (screen == Screen::drills && home_active_ && Menus::lobby_capture_view() == "home" &&
        std::getenv("AIMVAL_TEST_HOME_CHROMAS")) {
        static bool tested{};
        if (!std::exchange(tested, true)) check_home_chromas();
    }
    if (screen == Screen::drills && Menus::lobby_capture_view() == "watch" && menus_.path_.empty()) {
        if (lobby_board_status_.starts_with("Could not")) throw std::runtime_error(lobby_board_status_);
        if (!workshop_play_.valid() && action_ == MenuAction::none && lobby_boards_.contains(lobby_board_code_)) {
            auto* watch = document_->QuerySelector("[action=ml-board-watch]");
            if (!watch && !lobby_board_full_) {
                document_->GetElementById("ml-board-toggle")->Click();
            } else if (!watch) throw std::runtime_error("No Watch button on " + lobby_board_code_);
            else watch->Click();
        }
    }
    const char* hover_test = std::getenv("AIMVAL_TEST_MENU_HOVER");
    if (screen == Screen::drills || screen == Screen::servers) {
        Rml::ElementList names;
        document_->QuerySelectorAll(names, screen == Screen::drills
            ? ".home-server-name, .home-room-location" : "#server-list .directory-location, #server-list .wide");
        for (auto* name : names) fit_menu_label(*name);
    }
    const std::string_view hover_targets = hover_test ? hover_test : "";
    if (!hover_targets.empty() && !document_->HasAttribute("data-hover-tested") &&
        (screen != Screen::duel_lobby || !menus_.party_state.is_null()) &&
        (screen != Screen::servers || !menus_.servers.is_null()) &&
        document_->QuerySelector(std::string(hover_targets.substr(0, hover_targets.find(';'))))) {
        auto& context = ui_.context();
        Rml::Element* focus_target = nullptr;
        for (auto rest = hover_targets; !rest.empty();) {
            const auto separator = rest.find(';');
            const auto selector = std::string(rest.substr(0, separator));
            rest = separator == rest.npos ? std::string_view{} : rest.substr(separator + 1);
            auto* element = document_->QuerySelector(selector);
            if (!element || !element->IsVisible(true))
                throw std::runtime_error("Menu hover test: missing visible control " + selector);
            const auto position = element->GetAbsoluteOffset(Rml::BoxArea::Border);
            const auto size = element->GetBox().GetSize(Rml::BoxArea::Border);
            const auto original = element->GetObserverPtr();
            for (const float x : {0.12f, 0.30f, 0.50f, 0.70f, 0.88f}) {
                const int mouse_x = int(position.x + size.x * x);
                const int mouse_y = int(position.y + size.y * 0.5f);
                context.ProcessMouseMove(mouse_x, mouse_y, 0);
                auto* hit = context.GetHoverElement();
                if (!hit || !element->IsPseudoClassSet("hover"))
                    throw std::runtime_error(std::format("Menu hover test: pointer missed {} at ({}, {}), hit {} #{}",
                        selector, mouse_x, mouse_y, hit ? hit->GetTagName() : "none", hit ? hit->GetId() : ""));
                const auto hovered = hit->GetObserverPtr();
                update_content();
                if (screen_ == Screen::drills && !home_active_ && lobby_duels_open_) update_duel_panel();
                context.Update();
                if (!original || !hovered || context.GetHoverElement() != hovered.get() ||
                    !original->IsPseudoClassSet("hover"))
                    throw std::runtime_error("Menu hover test: update replaced or unhovered " + selector);
            }
            av::log(av::LogLevel::info, "Menu hover test passed: " + selector);
            focus_target = original.get();
        }
        context.ProcessMouseLeave();
        if (focus_target) focus_target->Focus(true);
        document_->SetAttribute("data-hover-tested", true);
    }
    if (screen == Screen::settings) layout_theme_cards();
    if (const auto scroll = std::exchange(playlist_pending_scroll_, std::nullopt)) {
        if (screen == Screen::drills && lobby_picks_.map == "Playlists") {
            if (auto* stage = document_->GetElementById("playlist-stage")) stage->SetScrollTop(*scroll);
        }
    }
    if (const char* test = std::getenv("AIMVAL_TEST_PLAYLIST_SCROLL");
        test && std::string_view(test) == "1" && Menus::lobby_capture_view() == "playlist-edit" &&
        screen == Screen::drills && playlist_scroll_test_step_ < 7) {
        auto* stage = document_->GetElementById("playlist-stage");
        if (!stage) throw std::runtime_error("Playlist scroll test: missing stage");
        switch (playlist_scroll_test_step_++) {
        case 0: {
            av::sim::Playlist playlist{"scroll-test", "Scroll test"};
            for (int i = 0; i < 40; ++i) playlist.items.push_back({"scroll-test"});
            playlists_ = {playlist};
            playlist_selected_ = playlist.id;
            playlist_runs_[playlist.id] = std::vector<av::sim::PlaylistRun>(40);
            update_playlists();
            break;
        }
        case 1:
            stage->SetScrollTop(300);
            playlist_scroll_test_list_ = stage->GetScrollTop();
            if (playlist_scroll_test_list_ < 1) throw std::runtime_error("Playlist scroll test: list did not scroll");
            update_playlists();
            break;
        case 2:
            if (std::abs(stage->GetScrollTop() - playlist_scroll_test_list_) > 1)
                throw std::runtime_error("Playlist scroll test: redraw lost list offset");
            handle_playlist_action("pl-history", stage);
            update_playlists();
            break;
        case 3: {
            stage->SetScrollTop(150);
            playlist_scroll_test_history_ = stage->GetScrollTop();
            if (playlist_scroll_test_history_ < 1) throw std::runtime_error("Playlist scroll test: history did not scroll");
            if (std::abs(playlist_scroll_test_history_ - playlist_scroll_test_list_) <= 1)
                throw std::runtime_error("Playlist scroll test: offsets are not distinct");
            auto* run = stage->QuerySelector("[action=pl-run]");
            if (!run) throw std::runtime_error("Playlist scroll test: missing run");
            handle_playlist_action("pl-run", run);
            update_playlists();
            break;
        }
        case 4:
            leave_playlist_history();
            update_playlists();
            break;
        case 5:
            if (std::abs(stage->GetScrollTop() - playlist_scroll_test_history_) > 1)
                throw std::runtime_error("Playlist scroll test: history offset not restored");
            leave_playlist_history();
            update_playlists();
            break;
        case 6:
            if (std::abs(stage->GetScrollTop() - playlist_scroll_test_list_) > 1)
                throw std::runtime_error("Playlist scroll test: list offset not restored");
            std::fprintf(stderr, "Playlist scroll test passed\n");
            break;
        }
    }
    if (std::exchange(lobby_reveal_selection_, false) && screen == Screen::drills) {
        // A newly rebuilt list has valid row offsets only after layout.
        if (auto* row = document_->GetElementById("ml-selected")) {
            row->ScrollIntoView(Rml::ScrollIntoViewOptions{Rml::ScrollAlignment::Nearest});
        }
    }
    // A rebuilt body only knows its scroll height after this layout, so reapply the
    // category scroll here when the pre-layout restore clamped to the old height.
    if (pending_scroll_ >= 0.0f) {
        Rml::Element* element = nullptr;
        if (import_.document) {
            element = import_.document->GetElementById("vi-body");
        } else if (document_) {
            element = document_->GetElementById("st-body");
        }
        if (element) {
            element->SetScrollTop(pending_scroll_);
            pending_scroll_ = -1.0f;
        }
    }
    return std::exchange(action_, MenuAction::none);
}

void PlayerScreens::ProcessEvent(Rml::Event& event)
{
    if (import_.document && event.GetTargetElement() &&
        event.GetTargetElement()->GetOwnerDocument() == import_.document) {
        handle_import_event(event);
        return;
    }
    if (screen_ == Screen::creator && handle_creator_detailed_event(event)) return;
    if (screen_ == Screen::collection && handle_collection_preview_event(event)) return;
    if (event.GetId() == Rml::EventId::Keyup) return;
    if (event.GetId() == Rml::EventId::Mousescroll && !event.GetParameter("ctrl_key", false)) {
        const auto vertical = event.GetParameter("wheel_delta_y", 0.f);
        const auto horizontal = event.GetParameter("wheel_delta_x", 0.f);
        const auto delta = std::abs(vertical) > std::abs(horizontal) ? vertical : horizontal;
        if (delta && scroll_home_shelf(event.GetTargetElement(), delta > 0 ? 1 : -1)) event.StopPropagation();
    }
    if (event.GetId() == Rml::EventId::Mousedown || event.GetId() == Rml::EventId::Mouseup ||
        event.GetId() == Rml::EventId::Mousemove || event.GetId() == Rml::EventId::Mousescroll) return;
    if (event.GetId() == Rml::EventId::Dragstart || event.GetId() == Rml::EventId::Drag
        || event.GetId() == Rml::EventId::Dragend) {
        if (screen_ == Screen::drills) { handle_playlist_drag(event); return; }
        handle_creator_hunter_drag(event);
        return;
    }
    if (event.GetId() == Rml::EventId::Mouseover) {
        if (screen_ == Screen::buy_menu) hover_buy(event.GetTargetElement());
        return;
    }
    if (event.GetId() == Rml::EventId::Mouseout) return;
    if (event.GetId() == Rml::EventId::Focus || event.GetId() == Rml::EventId::Blur) {
        if (screen_ == Screen::buy_menu && event.GetId() == Rml::EventId::Focus) hover_buy(event.GetTargetElement());
        // A blur also commits the active edit below. Returning here used to
        // discard names and numeric edits whenever a player clicked away.
        if (event.GetId() != Rml::EventId::Blur) return;
    }
    if (event.GetId() == Rml::EventId::Keydown) {
        if (event.GetPhase() == Rml::EventPhase::Capture) {
            const auto key = static_cast<Rml::Input::KeyIdentifier>(event.GetParameter("key_identifier", 0));
            if (menu_select_.keydown(event.GetTargetElement(), key)) event.StopPropagation();
            else if (screen_ == Screen::drills && event.GetCurrentElement() != document_) {
                handle_lobby_search_keydown(event);
            }
        } else {
            handle_keydown(event);
        }
        return;
    }
    if (event.GetId() == Rml::EventId::Change) {
        if (screen_ == Screen::drills && event.GetTargetElement() &&
            event.GetTargetElement()->GetId() == "practice-visibility") {
            const auto* field = static_cast<Rml::ElementFormControl*>(event.GetTargetElement());
            const bool solo = field->GetValue() == "solo";
            set_text(document_, "practice-load", t(solo ? "Load map" : "Host Practice"));
            document_->GetElementById("practice-positions")->SetClass("hidden", !solo);
            document_->GetElementById("practice-positions-heading")->SetClass(
                "hidden", !solo || practice_poses_.empty());
            return;
        }
        if (screen_ == Screen::match_overlay && event.GetTargetElement() &&
            event.GetTargetElement()->GetId() == "overlay-practice-agent") {
            const auto* field = static_cast<Rml::ElementFormControl*>(event.GetTargetElement());
            if (field->GetValue() != menus_.match_controls().practice_agent)
                menus_.request_match_overlay(MatchOverlayAction::practice_agent, field->GetValue());
            return;
        }
        if (screen_ == Screen::results && event.GetTargetElement() && event.GetTargetElement()->GetId() == "replay-seek") {
            if (!updating_replay_seek_)
                menus_.practice_playback_.seek(menus_.practice_timeline_, event.GetParameter<float>("value", 0));
            return;
        }
        const bool linebreak = event.GetParameter<bool>("linebreak", false);
        auto* target = event.GetTargetElement();
        if (target && (target->GetId() == "home-code" || target->GetId() == "room-code" ||
                       target->GetId() == "directory-code")) {
            if (target->GetId() == "home-code")
                document_->GetElementById("home-code-placeholder")->SetClass("hidden",
                    !static_cast<Rml::ElementFormControl*>(target)->GetValue().empty());
            if (linebreak) join_browser_room(static_cast<Rml::ElementFormControl*>(target)->GetValue());
            return;
        }
        if (screen_ == Screen::online && target && target->GetId() == "room-map") {
            update_pause_map_art(*document_->GetElementById("room-map-photo"),
                static_cast<Rml::ElementFormControlSelect*>(target)->GetValue());
            return;
        }
        if (screen_ == Screen::online && target && target->GetId() == "room-capacity") {
            set_text(document_, "room-capacity-label", "Players (" +
                static_cast<Rml::ElementFormControl*>(target)->GetValue() + ")");
            return;
        }
        if (screen_ == Screen::drills && target &&
            (target->GetId().starts_with("panel-") || target->GetId() == "home-bot-rank")) {
            if (target->GetId() == "panel-capacity") {
                const auto value = static_cast<Rml::ElementFormControl*>(target)->GetValue();
                document_->GetElementById("panel-capacity-label")->SetInnerRML(
                    "Players: " + std::to_string(std::stoi(value)));
                return;
            }
            change_duel_panel_control(*target);
            if (linebreak && target->GetId() == "panel-code") join_browser_room(menus_.duel_panel_code_);
            return;
        }
        if (screen_ == Screen::drills && home_active_ && target && target->GetId() == "home-chat-input") {
            const auto* field = static_cast<Rml::ElementFormControl*>(target);
            home_chat_drafts_[static_cast<int>(home_chat_scope_)] = field->GetValue();
            if (linebreak) send_home_chat();
            return;
        }
        if (screen_ == Screen::drills && home_active_ && target && target->GetId() == "home-chat-show-global") {
            if (!home_chat_syncing_checkbox_) {
                menus_.settings_.chat.show_global = target->HasAttribute("checked");
                menus_.save();
            }
            return;
        }
        if (screen_ == Screen::duel_lobby && target && target->GetId() == "duel-chat-input") {
            // RmlUi reports Enter as a change with linebreak. Send here and keep the focus in
            // the field like VALORANT; the generic path below would commit and blur it.
            if (linebreak) send_lobby_chat();
            return;
        }
        if (handle_lobby_input(target, linebreak)) {
            if (linebreak && target && target->GetTagName() == "input") {
                suppress_blur_commit_ = true;
                target->Blur();
                suppress_blur_commit_ = false;
            }
            return;
        }
        if (screen_ == Screen::creator && target && target->GetId() == "creator-weapon") {
            creator_["round"]["weapon"] =
                static_cast<Rml::ElementFormControl*>(target)->GetValue();
            return;
        }
        if (screen_ == Screen::duel_lobby && target && target->GetTagName() == "select") {
            const auto& id = target->GetId();
            const auto value = static_cast<Rml::ElementFormControl*>(target)->GetValue();
            if (id == "duel-vulcan-color") {
                if (!updating_vulcan_color_ && !value.empty())
                    menus_.duel_lobby_action("color", value);
                return;
            }
            if (id == "party-map") menus_.duel_lobby_settings({{"map", value}});
            if (id == "party-weapon") menus_.duel_lobby_settings({{"weapon", value}});
            if (id == "party-scenes" && !value.empty())
                menus_.duel_lobby_settings({{"scenes", std::stoi(value)}});
            if (id == "party-bot")
                menus_.duel_lobby_settings({{"bot", value.empty()
                    ? nlohmann::json(nullptr) : nlohmann::json(value)}});
            return;
        }
        handle_input_commit(target, !linebreak);
        if (linebreak && target && target->GetTagName() == "input") {
            suppress_blur_commit_ = true;
            target->Blur();
            suppress_blur_commit_ = false;
        }
        return;
    }
    if (event.GetId() == Rml::EventId::Blur) {
        if (suppress_blur_commit_) {
            return;
        }
        auto* target = event.GetTargetElement();
        if (!target || target->GetTagName() != "input") {
            return;
        }
        if (target->GetOwnerDocument() != document_) return;
        const auto& id = target->GetId();
        // Import needs an explicit Enter, search is live, and a cancelled
        // rename may still be focused while its element is being removed.
        if (id == "playlist-import" || id == "ml-search-input" || id == "home-chat-input" ||
            (id == "ml-rename-input" && !lobby_renaming_) ||
            (id == "playlist-name" && !playlist_editing_)) return;
        for (auto* el = ui_.context().GetHoverElement(); el; el = el->GetParentNode()) {
            if (el->GetAttribute<Rml::String>("action", {}) == "num-cancel") {
                return;
            }
        }
        const std::string field = target->GetAttribute<Rml::String>("field", {});
        bool creator_to_creator = false;
        if (field.starts_with("creator:")) {
            for (auto* el = ui_.context().GetHoverElement(); el; el = el->GetParentNode()) {
                if (el->GetTagName() == "input" &&
                    el->GetAttribute<Rml::String>("field", {}).starts_with("creator:")) {
                    creator_to_creator = true;
                    break;
                }
            }
        }
        if (handle_lobby_input(target, true)) {
            return;
        }
        handle_input_commit(target, creator_to_creator);
        return;
    }
    if (screen_ == Screen::drills && event.GetId() == Rml::EventId::Click &&
        menus_.account_panel_open()) {
        bool inside = false;
        for (auto* node = event.GetTargetElement(); node; node = node->GetParentNode()) {
            const auto& id = node->GetId();
            if (id == "account-panel" || id == "profile-card") {
                inside = true;
                break;
            }
        }
        if (!inside) {
            menus_.account_action("profile-close");
            update_ = true;
        }
    }
    auto* element = event.GetTargetElement();
    while (element && !element->HasAttribute("action")) {
        element = element->GetParentNode();
    }
    if (!element) {
        return;
    }
    handle_click(element, &event);
}

void PlayerScreens::handle_keydown(Rml::Event& event)
{
    const auto key = static_cast<Rml::Input::KeyIdentifier>(
        event.GetParameter("key_identifier", 0));
    auto* target = event.GetTargetElement();
    if (const auto action = target ? target->GetAttribute<Rml::String>("action", {}) : Rml::String{};
        (action == kofi_action ||
         (screen_ == Screen::drills && home_active_ && action.starts_with("home-chat-"))) &&
        (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER || key == Rml::Input::KI_SPACE)) {
        if (!target->HasAttribute("disabled")) handle_click(target, &event);
        event.StopPropagation();
        return;
    }
    if (target && target->IsClassSet("home-track") &&
        (key == Rml::Input::KI_LEFT || key == Rml::Input::KI_RIGHT) &&
        scroll_home_shelf(target, key == Rml::Input::KI_LEFT ? -1 : 1)) {
        event.StopPropagation();
        return;
    }
    if (screen_ == Screen::results && playlist_running_ && !playlist_paused_ && !menus_.replay_open_) {
        if (!playlist_recorded_ || action_ != MenuAction::none) return;
        if (key == Rml::Input::KI_SPACE || key == Rml::Input::KI_RETURN) {
            advance_playlist();
            event.StopPropagation();
            return;
        }
        if (key == Rml::Input::KI_R) {
            retry_playlist_round();
            event.StopPropagation();
            return;
        }
    }
    if (handle_lobby_keydown(event)) {
        return;
    }
    if (target && target->GetTagName() == "input") {
        if (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER) {
            const auto& id = target->GetId();
            if (id == "duel-chat-input" || id == "playlist-import" || id == "directory-code" ||
                id == "room-code" || id == "home-code" || id == "panel-code" || id == "home-chat-input") {
                // These fields submit through Change(linebreak).
            } else if (screen_ == Screen::drills && target->GetId() == "profile-name-input") {
                menus_.account_action("account-save-name",
                    static_cast<Rml::ElementFormControl*>(target)->GetValue());
            } else if (!handle_lobby_input(target, true)) {
                handle_input_commit(target, false);
            }
            event.StopPropagation();
        }
        return;
    }
    if (screen_ == Screen::agent_picker || screen_ == Screen::server_agent_picker) {
        auto* list = document_->GetElementById("ap-list");
        const int count = list->GetNumChildren();
        if (count == 0) return;
        const bool in_match = screen_ == Screen::agent_picker;
        const int digit = key >= Rml::Input::KI_1 && key <= Rml::Input::KI_9
            ? key - Rml::Input::KI_1 : key - Rml::Input::KI_NUMPAD1;
        if (in_match && key == Rml::Input::KI_N) {
            action_ = MenuAction::resume;
        } else if (in_match && digit >= 0 && digit < std::min(count, 9)) {
            handle_agent_action("ap-pick", list->GetChild(digit));
            handle_agent_action("ap-confirm", nullptr);
        } else if (key == Rml::Input::KI_LEFT || key == Rml::Input::KI_UP ||
                   key == Rml::Input::KI_RIGHT || key == Rml::Input::KI_DOWN) {
            int index = 0;
            for (int i = 0; i < count; ++i) {
                auto* card = list->GetChild(i);
                if (card == target || card->GetAttribute<Rml::String>("aria-pressed", "") == "true")
                    index = i;
                if (card == target) break;
            }
            int step = 1;
            if (key == Rml::Input::KI_UP || key == Rml::Input::KI_DOWN) {
                const auto y = list->GetChild(0)->GetAbsoluteOffset(Rml::BoxArea::Border).y;
                while (step < count && list->GetChild(step)->GetAbsoluteOffset(Rml::BoxArea::Border).y == y)
                    ++step;
            }
            const bool reverse = key == Rml::Input::KI_LEFT || key == Rml::Input::KI_UP;
            auto* card = list->GetChild((index + count + (reverse ? -step : step)) % count);
            handle_agent_action("ap-pick", card);
            card->Focus(true);
            card->ScrollIntoView(Rml::ScrollIntoViewOptions{Rml::ScrollAlignment::Nearest});
        } else if (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER ||
                   key == Rml::Input::KI_SPACE) {
            if (target && target->HasAttribute("action")) {
                if (!target->HasAttribute("disabled")) {
                    const auto action = target->GetAttribute<Rml::String>("action", "");
                    handle_agent_action(action, target);
                    if (in_match && action == "ap-pick" && key != Rml::Input::KI_SPACE)
                        handle_agent_action("ap-confirm", nullptr);
                }
            } else if (key != Rml::Input::KI_SPACE) {
                handle_agent_action("ap-confirm", nullptr);
            }
        } else {
            return;
        }
        event.StopPropagation();
    }
}

void PlayerScreens::handle_click(Rml::Element* element, Rml::Event* event)
{
    const auto action = element->GetAttribute<Rml::String>("action", {});
    if (const auto* url = title_bar_link(action)) {
        ShellExecuteW(nullptr, L"open", url, nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    if (action == "open-discord" && (screen_ == Screen::pause || screen_ == Screen::match_overlay)) {
        menus_.open_discord();
        return;
    }
    if (screen_ == Screen::drills && home_active_ && action.starts_with("home-chat-")) {
        handle_home_chat_action(*element, action);
        return;
    }
    if (action == "settings" && screen_ == Screen::settings) return;
    if (action == "collection" && screen_ == Screen::collection) return;
    if (action == "calibration" && screen_ == Screen::calibration) return;
    if (screen_ == Screen::collection && (menus_.match_collection() || menus_.return_to_ == Screen::pause) &&
        (action == "creator" || action == "online" || action == "calibration" ||
         action == "settings" || action == "quit")) return;
    const int index = element->GetAttribute<int>("index", -1);
    if (screen_ == Screen::results && action.starts_with("replay-")) {
        if (action == "replay-open" && !menus_.replay_open_) { replay_opened_ = std::chrono::steady_clock::now(); menus_.replay_open_ = true; menus_.replay_last_ns_ = 0; }
        else if (action == "replay-close") close_replay();
        else if (action == "replay-play") {
            if (menus_.practice_playback_.playing()) menus_.practice_playback_.pause();
            else {
                if (menus_.practice_playback_.progress(menus_.practice_timeline_) >= 1) menus_.practice_playback_.seek(menus_.practice_timeline_, 0);
                menus_.practice_playback_.play();
            }
            menus_.replay_last_ns_ = 0;
        } else if (action == "replay-speed") menus_.replay_speed_ = menus_.replay_speed_ == 1 ? 2 : menus_.replay_speed_ == 2 ? 0.5 : 1;
        return;
    }
    if (screen_ == Screen::drills && (action.starts_with("account-") ||
        action == "profile-open" || action == "profile-close")) {
        if (action == "account-save-name") {
            auto* field = dynamic_cast<Rml::ElementFormControl*>(
                document_->GetElementById("profile-name-input"));
            menus_.account_action(action, field ? field->GetValue() : std::string{});
        } else {
            menus_.account_action(action);
        }
        update_ = true;
        return;
    }
    if (screen_ == Screen::pause && action == "leave" && playlist_running_) {
        playlist_paused_ = true;
        lobby_picks_.map = "Playlists";
        playlist_selected_ = playlist_run_id_;
    }
    if (screen_ == Screen::results && playlist_running_ && !playlist_paused_) {
        if (!playlist_recorded_ || action_ != MenuAction::none) return;
        if (action == "pl-next") { advance_playlist(); return; }
        if (action == "leave") { advance_playlist(); return; }
        if (action == "pl-hide") {
            playlist_card_hidden_ = true;
            document_->GetElementById("playlist-result")->SetClass("hidden", true);
            return;
        }
        if (action == "pl-stop") {
            playlist_running_ = false;
            playlist_card_hidden_ = false;
            document_->GetElementById("playlist-result")->SetClass("hidden", true);
            return;
        }
        if (action == "retry") {
            retry_playlist_round();
            return;
        }
    }
    if (screen_ == Screen::pause && action.starts_with("practice-")) {
        if (menus_.practice_action && menus_.practice_selection_ && action_ == MenuAction::none)
            action_ = menus_.practice_action(action);
        update_ = true;
        return;
    }
    if (screen_ == Screen::drills && (action == "practice-map" || action == "practice-load" ||
        action == "practice-position")) {
        if (!practice_active_ || action_ != MenuAction::none) return;
        const auto map = element->GetAttribute<Rml::String>("value", {});
        if (map.empty() || map == "*" || std::ranges::find(menus_.maps_, map) == menus_.maps_.end()) return;
        if (action == "practice-map" && practice_map_ != map) {
            practice_map_ = map;
        } else if (practice_map_ == map) {
            const auto* visibility = static_cast<Rml::ElementFormControl*>(
                document_->GetElementById("practice-visibility"));
            if (action != "practice-position" && visibility->GetValue() != "solo") {
                if (menus_.connecting || menus_.party_busy) return;
                if (!menus_.account_signed_in()) {
                    menus_.account_action("account-sign-in");
                    return;
                }
                menus_.room_request = {.map = map, .mode = "practice",
                                       .private_room = visibility->GetValue() == "code"};
                action_ = MenuAction::connect;
                return;
            }
            menus_.practice_selection_ = Drill{
                .id = "practice-" + map, .name = menus_.map_name(map), .map = map,
                .type = "practice", .weapon = "vandal", .duration = 86400.0,
            };
            if (action == "practice-position") {
                if (index < 0 || static_cast<std::size_t>(index) >= practice_poses_.size()) {
                    menus_.practice_selection_.reset();
                    return;
                }
                menus_.practice_selection_->practice_pose = practice_poses_[index];
            }
            action_ = MenuAction::start;
        }
        update_ = true;
        return;
    }
    if (action == "nav-home" || action == "nav-drills" || action == "nav-practice" ||
        action == "nav-playlists" || action == "nav-profile") {
        if (action == "nav-profile") menus_.account_action("profile-open");
        else {
            document_->SetClass("updates-open", false);
            if (workshop_play_from_home_ && action != "nav-home") workshop_play_stale_ = true;
            home_active_ = action == "nav-home";
            if (!home_active_) set_home_chat_open(false);
            practice_active_ = action == "nav-practice";
            if (home_active_) home_workshop_failed_ = false;
            if (home_active_) {
                pending_playlist_tab_.reset();
                menus_.refresh_duel_panel();
            } else pending_playlist_tab_ = action == "nav-playlists";
        }
        menus_.set_screen(Screen::drills);
        update_ = true;
        return;
    }
    if (action == "nav-workshop" || action == "nav-creator-page") {
        if (screen_ == Screen::creator && action == "nav-workshop") {
            handle_creator_action("creator-workshop", element);
        } else if (screen_ == Screen::creator) {
            if (workshop_open_) handle_creator_action("workshop-close", element);
        } else {
            open_workshop_from_header_ = action == "nav-workshop";
            workshop_open_ = false;
            menus_.return_to_ = screen_;
            menus_.set_screen(Screen::creator);
        }
        update_ = true;
        return;
    }
    if (handle_home_action(action, element) || handle_lobby_action(action, element)) {
        update_ = true;
        return;
    }
    if (action == "summary-leave" || action == "summary-rematch") {
        menus_.close_duel_summary(action == "summary-rematch");
        return;
    }
    if (action == "open-duel-history" && index >= 0) {
        menus_.open_duel_history(static_cast<std::size_t>(index));
        return;
    }
    if (action == "creator-map" && event) {
        handle_creator_map(*event);
        return;
    }
    if (action == "map" && index >= 0 && size_t(index) < menus_.maps_.size()) {
        menus_.map_ = index;
        ensure_selection_matches();
        update_ = true;
    } else if (action == "type" && index >= 0 && size_t(index) < type_names.size()) {
        menus_.type_ = index;
        ensure_selection_matches();
        update_ = true;
    } else if (action == "favorites") {
        menus_.only_favorites_ = !menus_.only_favorites_;
        ensure_selection_matches();
        update_ = true;
    } else if (action == "rank" || action == "rank-next" || action == "rank-prev") {
        const int count = int(ranks.size());
        const int delta = action == "rank-prev" ? count - 1 : 1;
        menus_.settings_.rank = (menus_.settings_.rank + delta) % count;
        menus_.save();
        update_ = true;
    } else if ((action == "select" || action == "play" || action == "favorite") && index >= 0 &&
               size_t(index) < menus_.drills_.size()) {
        if (action == "select") {
            menus_.selected_ = size_t(index);
        } else if (action == "play") {
            menus_.selected_ = size_t(index);
            action_ = MenuAction::start;
        } else {
            auto& list = menus_.settings_.favorites;
            const auto& id = menus_.drills_[index].id;
            if (!std::erase(list, id)) {
                list.push_back(id);
            }
            menus_.save();
        }
        update_ = true;
    } else if (action == "quick-start") {
        ensure_selection_matches();
        if (!menus_.drills_.empty() && matches(menus_.selected())) {
            action_ = MenuAction::start;
        }
    } else if (action == "change-skin" && screen_ == Screen::pause) {
        collection_tab_ = catalog_.find_weapon(menus_.practice_held_key_) ? menus_.practice_held_key_ : "vandal";
        collection_preview_id_.clear();
        menus_.return_to_ = Screen::pause;
        menus_.set_screen(Screen::collection);
    } else if (action == "collection") {
        menus_.return_to_ = screen_;
        menus_.set_screen(Screen::collection);
    } else if (action == "calibration") {
        menus_.return_to_ = screen_;
        menus_.set_screen(Screen::calibration);
    } else if (action == "online") {
        if (menus_.quick_host_active()) return;
        menus_.error({});
        menus_.set_screen(Screen::online);
    } else if (action == "online-home") {
        if (!menus_.connecting && !menus_.party_busy && menus_.party_command.is_null()) {
            menus_.cancel_quick_host();
            menus_.error({});
            menus_.set_screen(Screen::drills);
        }
    } else if (action == "home-refresh") {
        menus_.error({});
        menus_.refresh_duel_panel();
    } else if (action == "home-join-code" || action == "join-room") {
        const auto* code = static_cast<Rml::ElementFormControl*>(document_->GetElementById(
            action == "home-join-code" ? "home-code" : "room-code"));
        join_browser_room(code->GetValue());
    } else if (action == "host-room") {
        host_online_room();
    } else if (action == "room-location") {
        const auto mode = static_cast<Rml::ElementFormControl*>(document_->GetElementById("room-mode"))->GetValue();
        if (mode == "deathmatch") return;
        const bool pc = element->GetAttribute<Rml::String>("value", "") == "pc";
        if (element->GetAttribute<Rml::String>("aria-pressed", "") == "true") return;
        if (!pc && menus_.quick_host && menus_.quick_host->role() == QuickHostSession::Role::host)
            menus_.cancel_quick_host();
        if (mode == "solo") menus_.settings_.duel_bot_server = pc ? 0 : 1;
        else menus_.settings_.duel_friend_server = pc ? 1 : 0;
        if (!room_join_feedback_) menus_.error({});
        menus_.save();
    } else if ((screen_ == Screen::servers && action.starts_with("dir-")) || action.starts_with("dir-sort-")) {
        directory_action(action, index);
    } else if (action == "servers") {
        menus_.duel_lobby_action("servers");
    } else if (action == "online-back") {
        if (!menus_.party_busy) menus_.set_screen(Screen::online);
    } else if (action == "join-server") {
        const auto code = element->GetAttribute<Rml::String>("code", {});
        if (screen_ == Screen::servers)
            static_cast<Rml::ElementFormControl*>(document_->GetElementById("directory-code"))
                ->SetValue(code);
        join_browser_room(code);
    } else if (action == "panel-join") {
        if (!menus_.account_signed_in() && !menus_.guest_can_join(menus_.duel_panel_code_)) {
            menus_.account_action("account-sign-in");
            return;
        }
        menus_.duel_lobby_action("play", menus_.duel_panel_code_);
    } else if (action == "panel-refresh") {
        menus_.refresh_duel_panel();
    } else if (action == "home-bot-toggle") {
        auto* options = document_->GetElementById("home-bot");
        const bool open = options->IsClassSet("hidden");
        const auto& settings = menus_.settings_;
        const auto map = settings.duel_map == "random" ? std::string("Random") : std::string(menus_.map_name(settings.duel_map));
        // A local bot duel turns the "any" weapon into the Vandal.
        const auto weapon = settings.duel_weapon == "any" ? std::string("Vandal") : title_case(settings.duel_weapon);
        set_text(document_, "home-bot-setup", std::format("{}: {}, {}",
            t(settings.duel_bot_server == 0 ? "This PC" : "Official (NAE)"), t(map), t(weapon)));
        options->SetClass("hidden", !open);
        element->SetAttribute("aria-expanded", open ? "true" : "false");
    } else if (action == "panel-solo" || action == "home-bot-duel") {
        action_ = menus_.launch_panel_duel(true);
    } else if (action == "panel-quick-host") {
        const auto* visibility = static_cast<Rml::ElementFormControl*>(
            document_->GetElementById("panel-visibility"));
        const auto* capacity = static_cast<Rml::ElementFormControl*>(
            document_->GetElementById("panel-capacity"));
        menus_.start_quick_host(menus_.account_signed_in() && menus_.quick_host_public_ok() &&
            visibility->GetValue() == "public",
            static_cast<std::size_t>(std::clamp(std::stoi(capacity->GetValue()), 2, 8)));
    } else if (action == "panel-quick-copy") {
        menus_.copy_quick_invite();
    } else if (action == "panel-quick-cancel") {
        menus_.cancel_quick_host();
    } else if (action == "copy-code" || action == "copy-invite") {
        if (!menus_.party_state.is_null()) menus_.copy_match_code(action == "copy-invite");
    } else if (action == "party-kick") {
        menus_.duel_lobby_action("kick");
    } else if (action == "party-timing") {
        const auto value = [&](const char* id) {
            auto* field = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById(id));
            return field ? field->GetValue() : std::string{};
        };
        menus_.duel_lobby_timing(value("party-freeze"), value("party-limit"));
    } else if (action == "leave-party") {
        menus_.duel_lobby_action("leave");
    } else if (action == "duel-color") {
        const int index = element->GetAttribute<int>("index", -1);
        if (index >= 0 && index <= 7) {
            menus_.duel_lobby_action("color", std::to_string(index));
        }
    } else if (action == "party-abilities") {
        if (!menus_.party_state.is_null())
            menus_.duel_lobby_settings({{"abilities", !menus_.party_state.value("abilities", false)}});
    } else if (action == "duel-agent") {
        const auto field = element->GetAttribute<Rml::String>("field", {});
        if (is_valid_duel_agent(field)) {
            menus_.duel_lobby_action("agent", field);
        }
    } else if (action == "send-chat") {
        send_lobby_chat();
    } else if (action == "ready-party") {
        menus_.duel_lobby_action("ready", menus_.duel_identity_name());
    } else if (action == "panel-host") {
        if (menus_.connecting || menus_.party_busy || !menus_.party_command.is_null()) return;
        if (!menus_.account_signed_in()) {
            menus_.account_action("account-sign-in");
            return;
        }
        const auto* map = static_cast<Rml::ElementFormControl*>(document_->GetElementById("panel-map"));
        menus_.room_request = {{}, map->GetValue(), "duelpool"};
        menus_.resolve_room_loadout(menus_.room_request);
        action_ = MenuAction::connect;
    } else if (action == "creator") {
        menus_.return_to_ = screen_;
        menus_.set_screen(Screen::creator);
    } else if (action == "agent-picker") {
        menus_.return_to_ = screen_;
        menus_.set_screen(Screen::agent_picker);
    } else if (action == "settings") {
        menus_.return_to_ = screen_;
        menus_.set_screen(Screen::settings);
    } else if (action == "update-later") {
        document_->SetClass("updates-open", false);
        if (const auto available = menus_.update_watcher.available()) menus_.dismissed_update = *available;
    } else if (action == "update-restart") {
        if (menus_.update_watcher.available()) action_ = MenuAction::update_restart;
    } else if (action == "updates") {
        menus_.error({});
        document_->SetClass("updates-open", true);
    } else if (action == "update-notes") {
        if (!open_updates_notes(running_build_version(av::executable_folder()))) {
            menus_.error("Could not open the AimVal launcher.");
        }
    } else if (action == "bar-sens") {
        const double step = element->GetAttribute<double>("step", 0.0);
        menus_.settings_.sensitivity =
            std::clamp(menus_.settings_.sensitivity + step, 0.001, 10.0);
        menus_.save();
        update_ = true;
    } else if (action == "settings-back") {
        menus_.return_from_settings();
    } else if (action == "overlay-resume") {
        menus_.request_match_overlay(MatchOverlayAction::resume);
    } else if (action == "overlay-spectate" && screen_ == Screen::match_overlay) {
        const auto controls = menus_.match_controls();
        if (controls.can_spectate) {
            menus_.request_match_overlay(controls.spectating ? MatchOverlayAction::play : MatchOverlayAction::spectate);
        }
    } else if (action == "overlay-collection" && screen_ == Screen::match_overlay) {
        menus_.request_match_overlay(MatchOverlayAction::collection);
    } else if (action == "overlay-settings") {
        menus_.request_match_overlay(MatchOverlayAction::settings);
    } else if (action == "overlay-leave") {
        menus_.request_match_overlay(MatchOverlayAction::leave);
    } else if (action == "overlay-copy-practice" && screen_ == Screen::match_overlay) {
        const auto code = menus_.match_controls().practice_code;
        if (!code.empty()) Rml::GetSystemInterface()->SetClipboardText(code);
    } else if (action == "overlay-pause") {
        menus_.request_match_overlay(menus_.match_controls().paused
            ? MatchOverlayAction::unpause : MatchOverlayAction::pause);
    } else if (action == "overlay-map") {
        auto* switch_btn = document_->GetElementById("btn-overlay-map");
        if (switch_btn && switch_btn->HasAttribute("disabled")) return;
        auto* maps = static_cast<Rml::ElementFormControl*>(document_->GetElementById("overlay-map"));
        menus_.request_match_overlay(MatchOverlayAction::change_map, maps->GetValue());
    } else if (action == "host-map-open") {
        const auto controls = menus_.match_controls();
        menus_.host_map_picker_open_ = controls.host && !controls.available_maps.empty();
    } else if (action == "host-map-cancel") {
        menus_.host_map_picker_open_ = false;
    } else if (action == "host-map-select") {
        const auto controls = menus_.match_controls();
        const auto map = element->GetAttribute<Rml::String>("map", {});
        if (controls.host && std::ranges::find(controls.available_maps, map) != controls.available_maps.end()
            && menus_.host_map_picker_open_.exchange(false)) {
            menus_.request_match_overlay(MatchOverlayAction::change_map, map);
        }
    } else if (action == "overlay-lobby") {
        menus_.request_match_overlay(MatchOverlayAction::back_to_lobby);
    } else if (action == "overlay-end") {
        menus_.request_match_overlay(MatchOverlayAction::end_session);
    } else if (action == "overlay-skip") {
        menus_.request_match_overlay(MatchOverlayAction::skip);
    } else if (action == "overlay-flag") {
        auto* reason = static_cast<Rml::ElementFormControl*>(document_->GetElementById("overlay-flag"));
        const auto value = reason->GetValue();
        const auto command = value == "stuck" ? MatchOverlayAction::flag_stuck :
            value == "seen" ? MatchOverlayAction::flag_seen :
            value == "angle" ? MatchOverlayAction::flag_angle : MatchOverlayAction::flag_other;
        menus_.request_match_overlay(command);
    } else if (action == "buy-weapon" || action == "buy-armor") {
        buy_clicked_ = element->GetAttribute<Rml::String>("item", {});
        menus_.request_buy(buy_clicked_);
    } else if (action == "buy-close") {
        menus_.request_buy_close();
    } else if (action == "resume") {
        action_ = MenuAction::resume;
    } else if (action == "finish") {
        action_ = MenuAction::finish;
    } else if (action == "retry") {
        action_ = MenuAction::start;
    } else if (action == "leave") {
        if (screen_ == Screen::collection) {
            back_from_collection();
        } else if (menus_.connecting || menus_.party_busy) {
            return;
        } else if (screen_ == Screen::settings || screen_ == Screen::calibration) {
            menus_.set_screen(Screen::drills);
        } else {
            action_ = MenuAction::leave;
        }
    } else if (action == "quit") {
        action_ = MenuAction::quit;
    } else if (handle_settings_action(action, element)) {
        update_ = true;
    } else if (handle_collection_action(action, element)) {
        update_ = true;
    } else if (handle_calibration_action(action, element)) {
        update_ = true;
    } else if (handle_agent_action(action, element)) {
        update_ = true;
    } else if (handle_duel_setup_action(action, element, event)) {
        update_ = true;
    } else if (handle_creator_action(action, element)) {
        update_ = true;
    }
}

void PlayerScreens::back_from_collection()
{
    if (menus_.match_collection()) menus_.request_match_overlay(MatchOverlayAction::collection_back);
    else menus_.return_from_collection();
}

void PlayerScreens::scroll_home_chat(std::uintptr_t wp, std::intptr_t lp)
{
    if (!document_ || screen_ != Screen::drills || menus_.screen_ != screen_ ||
        !home_active_ || !home_chat_open_) return;
    const auto window = static_cast<HWND>(menus_.window_);
    POINT cursor{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    RECT bounds{};
    if (!ScreenToClient(window, &cursor) || !GetClientRect(window, &bounds) ||
        bounds.right <= 0 || bounds.bottom <= 0 || !PtInRect(&bounds, cursor)) return;
    auto& context = ui_.context();
    const auto dimensions = context.GetDimensions();
    const auto point = Rml::Vector2f{float(cursor.x) * dimensions.x / bounds.right,
                                    float(cursor.y) * dimensions.y / bounds.bottom};
    auto* log = document_->GetElementById("home-chat-log");
    if (!log || !log->IsVisible(true)) return;
    for (auto* hit = context.GetElementAtPoint(point); hit; hit = hit->GetParentNode()) {
        if (hit != log) continue;
        constexpr float pixels_per_notch = 80.f;
        log->SetScrollTop(log->GetScrollTop() - pixels_per_notch * context.GetDensityIndependentPixelRatio() *
            GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
        return;
    }
}

bool PlayerScreens::message(unsigned msg, std::uintptr_t wp, std::intptr_t lp)
{
    if (msg == WM_KILLFOCUS) creator_fly_keys_ = 0;
    if (screen_ == Screen::collection && (msg == WM_KILLFOCUS || msg == WM_CAPTURECHANGED))
        end_collection_drag();
    if (!document_ || (screen_ != menus_.screen_ && screen_ != Screen::match_overlay &&
                        screen_ != Screen::buy_menu &&
                        !(screen_ == Screen::collection && menus_.match_collection()))) {
        return false;
    }
    if (msg == WM_DROPFILES && import_.document) {
        const auto drop = reinterpret_cast<HDROP>(wp);
        std::vector<std::filesystem::path> files;
        const auto count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
            std::wstring name(DragQueryFileW(drop, i, nullptr, 0) + 1, L'\0');
            name.resize(DragQueryFileW(drop, i, name.data(), static_cast<UINT>(name.size())));
            files.emplace_back(name);
        }
        DragFinish(drop);
        add_import_files(files);
        return true;
    }
    // Asked of the context after each move: leaving a tile for the background raises no event,
    // and a redraw under a resting pointer must not count.
    const bool buy_move = msg == WM_MOUSEMOVE && screen_ == Screen::buy_menu;
    if (buy_move) buy_sound_.pointer(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
    const bool handled = ui_.process_message(menus_.window_, msg, wp, lp);
    menu_select_.update(ui_.context().GetFocusElement());
    if (buy_move && buy_sound_.over(ui_.context().GetHoverElement())) menus_.request_buy_hover();
    return handled;
}

bool PlayerScreens::dismiss_menu_select()
{
    return menu_select_.dismiss(ui_.context().GetFocusElement());
}

bool PlayerScreens::capture_open_control(std::string_view selector)
{
    if (selector == "collection-preview-ready") return collection_capture_settled();
    if (!document_) return false;
    const double now = av::monotonic_ns() / 1e9;
    if (capture_control_opened_at_ > 0) return now - capture_control_opened_at_ >= 0.20;
    for (int i = 0; i < capture_control_stage_; ++i) {
        const auto separator = selector.find('|');
        if (separator == std::string_view::npos) return false;
        selector.remove_prefix(separator + 1);
    }
    const auto separator = selector.find('|');
    const auto current = selector.substr(0, separator);
    const auto modifier = current.find("::");
    const auto query = current.substr(0, modifier);
    const auto command = modifier == current.npos ? std::string_view{} : current.substr(modifier + 2);
    auto* modal = import_.document ? import_.document->QuerySelector(std::string(query)) : nullptr;
    auto* control = modal ? modal : document_->QuerySelector(std::string(query));
    if (!control || !control->IsVisible(true)) return false;
    const auto action = control->GetAttribute<Rml::String>("action", {});
    if (action == "host-room" && control->HasAttribute("disabled")) return false;
    const auto& capture = Menus::lobby_capture_view();
    const bool buddy_control = screen_ == Screen::collection && collection_tab_ == "buddies" &&
        (capture == "buddies-anonymous" || capture == "buddies-locked" || capture == "buddies-earned") &&
        !control->HasAttribute("disabled") && (action == "col-pick" || action == "col-buddy-equip");
    const std::wstring_view lobby = menus_.account_.endpoint;
    const bool loopback = lobby.starts_with(L"http://127.0.0.1:") && lobby.find_first_of(L"?#@\\") == lobby.npos;
    const bool guide_control = modal && !import_.steps.empty() &&
        (action == "welcome-next" || action == "welcome-back" || action == "welcome-step" ||
         action == "welcome-servers" || action == "vi-close" || action == "vi-detect" ||
         action == "vi-apply" || action == "vi-undo");
    if (guide_control && (command == "enter" || command == "space")) {
        const auto key = command == "enter" ? Rml::Input::KI_RETURN : Rml::Input::KI_SPACE;
        control->Focus(true);
        ui_.context().ProcessKeyDown(key, 0);
        ui_.context().ProcessKeyUp(key, 0);
    } else if (loopback && command == "nonempty") {
        if (control->GetInnerRML().empty()) return false;
    } else if (control->GetTagName() == "select" || control->GetTagName() == "input" || command == "scroll") {
        control->ScrollIntoView({Rml::ScrollAlignment::Nearest, Rml::ScrollAlignment::Nearest,
                                 Rml::ScrollBehavior::Instant, Rml::ScrollParentage::Closest});
        if (control->GetTagName() == "select" && command.empty()) {
            control->Focus();
            if (!menu_select_.keydown(control, Rml::Input::KI_RETURN)) return false;
        } else if (control->GetTagName() == "select" && command.starts_with("value=") &&
                   (screen_ == Screen::online || (screen_ == Screen::settings &&
                       (query == "#xh-local" || query == "#xh-map" || query == "#xh-pro-map")))) {
            auto& select = *static_cast<Rml::ElementFormControlSelect*>(control);
            select.SetValue(std::string(command.substr(6)));
            if (select.GetValue() != command.substr(6)) return false;
        } else if (control->GetTagName() == "input" && command != "scroll") {
            control->Focus(true);
            if (command.starts_with("text=")) {
                static_cast<Rml::ElementFormControlInput*>(control)->Select();
                const auto value = command.substr(5);
                if (value.empty()) {
                    ui_.context().ProcessKeyDown(Rml::Input::KI_DELETE, 0);
                    ui_.context().ProcessKeyUp(Rml::Input::KI_DELETE, 0);
                } else {
                    ui_.context().ProcessTextInput(std::string(value));
                }
            } else if (command == "enter") {
                ui_.context().ProcessKeyDown(Rml::Input::KI_RETURN, 0);
                ui_.context().ProcessKeyUp(Rml::Input::KI_RETURN, 0);
            }
        }
    } else if (guide_control || action == "welcome-open" ||
               buddy_control || (screen_ == Screen::match_overlay && action == "overlay-collection") ||
               action == "vid-cap" || action == "ml-toggle-sort" || action == "col-weapon-toggle" ||
               action == "col-inspect-open" || action == "ov-open" ||
               action == "home-chat-toggle" || action == "home-bot-toggle" || action == "tracer-expand" || action == "tracer-mode" || action == "cal-history" ||
               (screen_ == Screen::settings && (action == "xh-pro" || action == "xh-undo" ||
                   action == "xh-scope" || action == "xh-bg-step")) ||
               (Menus::lobby_capture_view() == "home" &&
                (action == "home-chat-people" || action == "home-chat-name")) ||
               (screen_ == Screen::online && (action == "room-location" || action == "online-home")) ||
               (loopback && (action == "host-room" || action == "join-server" || action == "join-room" ||
                             action == "panel-quick-cancel")) ||
               (Menus::lobby_capture_view() == "practice" &&
                (action == "practice-map" || action == "practice-load" || action == "practice-position"))) {
        control->Click();
    } else {
        return false;
    }
    if (separator == std::string_view::npos) capture_control_opened_at_ = now;
    else ++capture_control_stage_;
    return false;
}

std::string PlayerScreens::buy_icon(std::string_view id) const
{
    const auto icon = resolve_equipment_icon(id, [&](std::string_view path) {
        return has_asset(path);
    });
    return icon.empty() ? std::string{} : "/" + icon;
}

void PlayerScreens::hover_buy(Rml::Element* element)
{
    while (element && !element->HasAttribute("item")) element = element->GetParentNode();
    if (!element) return;
    const auto id = element->GetAttribute<Rml::String>("item", {});
    if (id == buy_hover_) return;
    buy_hover_ = id;
    set_text(document_, "buy-detail", buy_detail_html(id, menus_.buy_state(), menus_.buy_data(),
        [this](const std::string& item) { return buy_icon(item); }));
}

void PlayerScreens::update_buy_menu()
{
    ui_.context().SetDensityIndependentPixelRatio(buy_menu_ratio(buy_size_[0], buy_size_[1]));
    const auto state = menus_.buy_state();
    if (buy_menu_drawn_ && *buy_menu_drawn_ == state) return;
    std::string bought, refused;
    if (!buy_menu_drawn_) {
        document_->AddEventListener("focus", this, true);
    } else {
        // Gun picks close the menu at once, so only an armor pick is left open long enough to animate.
        if (state.armor != buy_menu_drawn_->armor) bought = state.armor;
        if (!state.notice.empty() && buy_menu_drawn_->notice.empty()) refused = buy_clicked_;
    }
    buy_menu_drawn_ = state;
    set_text(document_, "buy-scale", buy_menu_html(state, menus_.buy_data(), buy_hover_,
        [this](const std::string& id) { return buy_icon(id); }, bought, refused, state.deathmatch_phase));
}

}
