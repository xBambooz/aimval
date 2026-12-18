#include "player_screens.hpp"
#include "../../apps/client/drill_recording.hpp"
#include "duel_preview.hpp"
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

#include "av/platform/window.hpp"
#include "av/render/d3d11_renderer.hpp"

#include <RmlUi/Core.h>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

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
#include <stdexcept>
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

std::filesystem::path preference_file(std::filesystem::path settings)
{
    return settings.replace_extension(".imgui-ui");
}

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
    case Screen::agent_picker: return "ui/screens/agent_picker.rml";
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
        auto portrait = combat_report_agent_texture(opp.agent_id, opp.agent_color);
        if (!has_asset(portrait)) portrait = combat_report_agent_texture(opp.agent_id);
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
            side_cls(false, opp.damage_dealt),
            arrow_rml(false, opp.damage_dealt),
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
        element->SetInnerRML(rml);
    }
}

bool has_imgui_preference(const std::filesystem::path& settings)
{
    std::error_code error;
    return !settings.empty() && std::filesystem::is_regular_file(preference_file(settings), error);
}

void Menus::save_menu_backend()
{
    if (path_.empty()) {
        return;
    }
    try {
        auto preference = preference_file(path_);
        if (!use_rml_) {
            std::filesystem::create_directories(preference.parent_path());
            std::ofstream file(preference, std::ios::app);
            if (!file) {
                throw std::runtime_error("Could not open menu preference");
            }
        } else {
            std::filesystem::remove(preference);
        }
    } catch (const std::exception&) {
        use_rml_ = !has_imgui_preference(path_);
        error_ = "Could not save menu preference.";
    }
}

PlayerScreens::PlayerScreens(Menus& menus, const av::D3D11Renderer& renderer)
    : menus_(menus), ui_(renderer.device(), renderer.context(), av::executable_folder() / "data"),
      data_(av::executable_folder() / "data"),
      i18n_(I18nCatalog::load(data_, menus.ui_prefs_.language)),
      catalog_(CollectionCatalog::load(data_))
{
    ensure_playlist_elements_registered();
    register_creator_detail_element();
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

std::string PlayerScreens::equipped_buddy(std::string_view weapon) const
{
    if (!workshop_session_ || workshop_session_->token.empty() || workshop_identity_.valid() || workshop_identity_stale_)
        return "none";
    return av::workshop::equipped_buddy(*workshop_session_, menus_.ui_prefs_.buddy_selections, weapon);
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
        set_text(document_, id, t(fallback));
    };
    for (const auto& [id, label] : {std::pair{"nav-lobby-l", "VALORANT Training"},
             std::pair{"nav-creator-l", "Creator"}, std::pair{"nav-online-l", "Online"},
             std::pair{"nav-collection-l", "Collection"},
             std::pair{"nav-calibration-l", "Calibration"},
             std::pair{"nav-settings-l", "Settings"}}) {
        translate_id(id, label);
    }
    if (screen_ == Screen::drills) {
        translate_id("quick-start", "Quick start");
        translate_id("nav-quit", "Quit");
    } else if (screen_ == Screen::pause) {
        translate_id("pause-title", "Paused");
        translate_id("btn-resume", "Resume");
        translate_id("btn-change-skin", "Change skin");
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
        translate_id("btn-retry", "Play again");
        translate_id("btn-leave", "Drills");
    } else if (screen_ == Screen::match_overlay) {
        translate_id("match-overlay-title", "Match");
        translate_id("btn-overlay-resume", "Resume");
        translate_id("btn-overlay-settings", "Settings");
        translate_id("btn-overlay-leave", "Leave");
    } else if (screen_ == Screen::buy_menu) {
    } else if (screen_ == Screen::settings) {
        translate_id("settings-title", "Settings");
        translate_id("nav-back", "Back");
    } else if (screen_ == Screen::collection) {
        translate_id("nav-quit", "Quit");
    } else if (screen_ == Screen::agent_picker) {
        translate_id("ap-title", "Pick your agent");
        translate_id("ap-close", "Close");
        translate_id("ap-hint", "1 / 2 / 3 / 4 / 5 or click to pick, N or Esc to close");
    }
}

void PlayerScreens::update_online()
{
    std::string maps, ranks, weapons = "<option value='any'>Any</option>";
    for (const auto& map : menus_.maps_) {
        if (av::net::map_assets(map)) {
            maps += std::format("<option value='{}'>{}</option>", markup(map),
                                markup(menus_.map_name(map)));
        }
    }
    for (const auto index : duel_bot_display_order) {
        const auto rank = duel_bot_ids[index];
        ranks += std::format("<option value='{}'>{}</option>", rank, duel_bot_label(rank));
    }
    set_text(document_, "room-map", maps);
    set_text(document_, "room-rank", ranks);
    const auto rules = av::read_json(data_ / "rulesets/duels.json");
    for (const auto& tier : rules.at("loadouts")) {
        const auto label = tier.at("name").get<std::string>();
        for (const auto& entry : tier.at("weapons")) {
            const auto weapon = entry.get<std::string>();
            weapons += std::format("<option value='{}' {}>{} / {}</option>",
                markup(weapon), weapon == "vandal" ? "selected='selected'" : "",
                markup(label), markup(title_case(weapon)));
        }
    }
    set_text(document_, "room-weapon", weapons);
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

// openVaim split loading screen: title, minimap and stages left, map art right.
void PlayerScreens::update_loading()
{
    const bool room = screen_ == Screen::connecting;
    const bool changing = !room && !menus_.connecting_map.empty();
    const auto map = !menus_.connecting_map.empty() ? menus_.connecting_map
        : room ? menus_.room_request.map : menus_.selected().map;
    const auto map_label = map.empty() ? std::string{} : t(menus_.map_name(map));
    set_text(document_, "drill-name", room || changing
        ? (map_label.empty() ? t("Duel") : map_label) : markup(menus_.selected().name));

    // port: app/site/next/js/ChJ6FlD4.js loading-art-v1 @91eb5be.
    const std::string special = room ? "duel"
        : map.starts_with("aimrush") ? "aimrush" : map == "fastreflex" ? "fastaim" : "";
    std::string image;
    if (!special.empty()) {
        const auto key = "local/loading/maps/" + special
            + (room ? ".loading.webp" : ".cover.webp");
        if (has_asset(key)) image = "/" + key;
    }
    if (image.empty()) image = cover(map);
    const auto show = [&](const char* id, bool visible) {
        if (auto* element = document_->GetElementById(id)) {
            element->SetProperty("display", visible ? "block" : "none");
        }
    };
    if (auto* art = document_->GetElementById("cover"); art && !image.empty()) {
        art->SetAttribute("src", image);
    }
    show("cover", !image.empty());
    show("cover-fallback", image.empty());
    if (image.empty() && !map_label.empty()) set_text(document_, "cover-fallback", map_label);
    const auto plan = "aim-maps/" + map + ".minimap.png";
    const bool has_plan = !map.empty() && has_asset(plan);
    if (auto* minimap = document_->GetElementById("minimap"); minimap && has_plan) {
        minimap->SetAttribute("src", "/" + plan);
    }
    show("minimap", has_plan);

    const std::vector<std::string_view> steps = room
        ? std::vector<std::string_view>{"Connecting to room", "Loading map", "Waiting for players"}
        : changing ? std::vector<std::string_view>{"Loading map", "Entering"}
        : std::vector<std::string_view>{"Loading map", "Preparing drill", "Entering"};
    const int count = static_cast<int>(steps.size());
    const int step = std::clamp(menus_.loading_step, 0, count - 1);
    set_text(document_, "loading-status", t(steps[step]));
    std::string list;
    for (int i = 0; i < count; ++i) {
        list += std::format("<div class='loading-step {}'><span>{}</span>{}</div>",
                            i == step ? "es-text" : i < step ? "es-soft" : "es-muted",
                            i + 1, t(steps[i]));
    }
    set_text(document_, "loading-steps", list);
}

// The frame loop owns progress. Only the decorative motion uses wall time.
void PlayerScreens::tick_loading_motion()
{
    const bool motion = !ui_reduced_motion() &&
        menus_.settings_.interface_mode != InterfaceMode::performance;
    const auto now = std::chrono::steady_clock::now();

    const bool room = screen_ == Screen::connecting;
    const std::string destination =
        std::string(room ? "room:" : "local:") + menus_.connecting_map;
    if (!loading_motion_started_ || destination != loading_destination_) {
        loading_motion_started_ = true;
        loading_destination_ = destination;
        loading_started_at_ = now;
    }

    // Wall clock, as the upstream CSS animation: a frame long after the previous
    // present skips ahead instead of freezing the segment between draws.
    const float elapsed =
        std::chrono::duration<float>(now - loading_started_at_).count();

    const float target = menus_.loading_fill >= 0.f ? menus_.loading_fill * 100.f : -1.f;
    if (auto* track = document_->GetElementById("loading-track")) {
        track->SetClass("is-unknown", target < 0.f);
    }
    if (auto* fill = document_->GetElementById("loading-fill")) {
        fill->SetProperty("width", std::format("{:.2f}%", std::clamp(target, 0.f, 100.f)));
    }
    if (auto* sweep = document_->GetElementById("loading-sweep")) {
        const auto [left, right] = loading::visible_sweep(elapsed + .55f, motion);
        sweep->SetProperty("left", std::format("{:.2f}%", left * 100.f));
        sweep->SetProperty("width", std::format("{:.2f}%", (right - left) * 100.f));
    }
}

void PlayerScreens::update_duel_lobby()
{
    const auto& lobby = menus_.party_state;
    if (lobby.is_null()) return;
    const auto map = lobby.at("map").get<std::string>();
    const auto image = cover(map);
    set_text(document_, "duel-map", std::format(
        "{}<div class='duel-map-label es-scrim'><strong>{}</strong><span class='es-soft'>{}</span></div>",
        image.empty() ? "" : std::format("<img src='{}'/>", markup(image)),
        markup(lobby.at("mapName").get<std::string>()),
        markup(title_case(lobby.at("weapon").get<std::string>()))));
    set_text(document_, "match-code", markup(lobby.at("code").get<std::string>()));
    const auto& players = lobby.at("players");
    const bool host = lobby.value("host", false);
    const auto& bot = lobby.at("bot");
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
                    "<input class='es-input' id='{}' type='text' maxlength='12' "
                    "placeholder='Scene default' value='{}'/>", id, show_seconds(key, "")));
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
            controls += timing("party-freeze", "Freeze (s)", "freezeSeconds") +
                        timing("party-limit", "Time limit (s)", "timeLimitSeconds");
            controls += "<div class='duel-actions'><button action='party-timing' "
                        "class='es-control'>Apply timing</button>";
            if (players.size() == 2)
                controls += "<button action='party-kick' class='es-control'>Kick guest</button>";
            settings->SetInnerRML("<div class='duel-settings'>" + controls + "</div></div>");
        } else {
            settings->SetInnerRML(std::format(
                "<div class='duel-settings es-soft'>Scenes: {}<br/>Freeze (s): {}<br/>"
                "Time limit (s): {}</div>",
                scenes ? std::to_string(scenes) : "Unlimited",
                show_seconds("freezeSeconds", "Scene default"),
                show_seconds("timeLimitSeconds", "Scene default")));
        }
    }
    set_text(document_, "duel-count", std::format("{}/2 players", players.size()));
    static constexpr std::array<const char*, 8> color_names{
        "Purple", "Blue", "Cyan", "Green", "Yellow", "Orange", "Pink", "Red"};
    static constexpr std::array<const char*, 8> color_hexes{
        "#B35DFF", "#3DA4F6", "#2EC6D3", "#89CA63", "#DECB37", "#EA8F5B", "#D780DC", "#ED499D"};
    std::string roster;
    bool ready = false;
    int own_color = std::clamp(menus_.settings_.duel_color, 0, 7);
    // KAY/O baked in each Vulcan color (tools/ui/bake-kayo-colors.py); a plain swatch when missing.
    const bool kayo_colors = has_asset("/ui/kayo_colors/kayo_0.png");
    const auto color_icon = [&](int index, const char* image_class) {
        return duel_portrait_markup(index, image_class, kayo_colors);
    };
    for (const auto& player : players) {
        const bool you = player.at("you") == true;
        const bool member_ready = player.at("ready") == true;
        const int seat_color = std::clamp(player.value("color", 0), 0, 7);
        if (you) {
            ready = member_ready;
            own_color = seat_color;
        }
        roster += std::format(
            "<div class='duel-seat es-raised'><span class='duel-seat-name'>"
            "{}<span class='duel-seat-label'>{}{}</span></span>"
            "<span class='duel-seat-state {}'>{}</span></div>",
            color_icon(seat_color, "duel-seat-kayo"),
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
    std::string colors_markup;
    for (int i = 0; i < 8; ++i) {
        const std::string swatch = color_icon(i, "duel-kayo");
        colors_markup += std::format(
            "<button action='duel-color' index='{}' class='es-control duel-color-btn {} {}'>{}{}</button>",
            i, kayo_colors ? "duel-color-kayo" : "", own_color == i ? "es-red-wash" : "", swatch,
            color_names[i]);
    }
    set_text(document_, "duel-colors", colors_markup);
    set_text(document_, "party-ready", ready ? "Unready" : "Ready");
    // The newest lines that fit the log; each name keeps its seat color.
    const auto& chat = menus_.duel_chat;
    if (auto* section = document_->GetElementById("duel-chat")) {
        section->SetProperty("display", chat.supported() ? "block" : "none");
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
            color_hexes[std::clamp(line.color, 0, 7)], markup(line.name), markup(line.text));
    }
    if (chat_markup.empty()) chat_markup = "<div class='duel-chat-line es-muted'>No messages yet</div>";
    set_text(document_, "duel-chat-log", chat_markup);
}

void PlayerScreens::send_lobby_chat()
{
    auto* field = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("duel-chat-input"));
    if (field && menus_.duel_lobby_chat(field->GetValue())) field->SetValue("");
}

std::string PlayerScreens::lobby_row(const nlohmann::json& entry) const
{
    const auto map = entry.at("map").get<std::string>();
    const auto image = cover(map);
    const auto blocked = directory::unavailable(entry);
    const auto count = [&](const char* key) {
        const int value = directory::number(entry, key);
        return value < 0 ? std::string("?") : std::to_string(value);
    };
    const auto ping = directory::number(entry, "ping");
    const auto detail = entry.value("arena", false)
        ? std::string(menus_.map_name(map)) + (ping > 0 ? std::format("  {} ms", ping) : "")
        : title_case(entry.value("weapon", ""));
    const bool signed_in = menus_.account_signed_in();
    return std::format(
            "<div class='server-row es-raised'>{}<div class='server-map'><strong>{}</strong>"
            "<span class='es-muted'>{}</span></div>"
            "<span class='server-count es-soft'>{}/{}</span>"
            "{}</div>",
            image.empty() ? "" : std::format("<img class='server-thumb' src='{}'/>", markup(image)),
            markup(entry.at("name").get<std::string>()),
            markup(detail), count("count"), count("capacity"),
            !blocked.empty() ? "<span class='server-blocked es-muted'>" + blocked + "</span>"
            : std::format("<button action='join-server' code='{}' class='es-primary'{}>Join</button>",
                          entry.value("code", ""), signed_in ? "" : " disabled='disabled'"));
}

void PlayerScreens::directory_action(const std::string& action, int index)
{
    using Page = DuelAccount::Page;
    using nlohmann::json;
    auto& a = menus_.account_;
    update_ = true;
    if (action == "dir-back") return menus_.server_back();
    if (action == "dir-cancel") return menus_.cancel_login();
    if (action == "dir-join") {
        if (!menus_.account_signed_in()) return;
        const auto* field = static_cast<Rml::ElementFormControl*>(document_->GetElementById("directory-code"));
        menus_.duel_lobby_action("join", field->GetValue());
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
        menus_.server_descending_ = menus_.server_sort_ == key && !menus_.server_descending_;
        menus_.server_sort_ = key;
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
        a.previous.clear();
        if (action == "dir-current" || action == "dir-board") a.period.clear();
        if (action == "dir-lifetime") a.period = "lifetime";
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

void PlayerScreens::update_servers()
{
    using Page = DuelAccount::Page;
    using nlohmann::json;
    auto& a = menus_.account_;
    const bool browser = a.page == Page::servers;
    const bool standings = a.page == Page::standings;
    const bool owner = a.page == Page::owner;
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
        const auto sort = [&](std::string key, std::string label, bool wide = false) {
            if (menus_.server_sort_ == key) label += menus_.server_descending_ ? " desc" : " asc";
            return button("sort-" + key, label, -1, wide ? "wide es-quiet" : "es-quiet");
        };
        head = "<div class='directory-row es-muted'>" + sort("name", "Server", true) +
            sort("map", "Map", true) + sort("count", "Players") + sort("ping", "Ping") +
            "<span class='rules'>Abilities</span><span>Time left</span><span></span></div>";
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
            const auto& l = left->at(menus_.server_sort_);
            const auto& r = right->at(menus_.server_sort_);
            if ((l == -1) != (r == -1)) return r == -1;
            return menus_.server_descending_ ? l > r : l < r;
        });
        for (const auto* entry : visible) {
            const auto& row = *entry;
            const auto code = row.value("code", "");
            const auto blocked = directory::unavailable(row);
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
            rows += std::format("<div class='directory-row {}'><span class='wide'>{}</span>"
                "<span class='wide'>{}</span><span>{}</span><span>{}</span><span class='rules'>{}</span>"
                "<span>{}</span>{}</div>", code == menus_.selected_code_ ? "es-red-wash" : "es-raised",
                markup(row.value("name", "")), markup(menus_.map_name(row.value("map", ""))),
                count < 0 || capacity < 0 ? "Unknown" : std::format("{}/{}", count, capacity),
                ping > 0 ? std::format("{} ms", ping) : unknown, markup(rules),
                seconds < 0 ? unknown : std::format("{}:{:02}", seconds / 60, seconds % 60),
                blocked.empty() ? std::format("<button action='join-server' code='{}' class='es-primary'{}>Join</button>",
                                              code, menus_.account_signed_in() ? "" : " disabled='disabled'")
                                : "<span class='es-muted'>" + blocked + "</span>");
        }
        if (rows.empty()) rows = menus_.duel_list_failed_ ? "Lobby unavailable. Refresh to retry." :
            menus_.servers.is_null() ? "Finding servers..." : menus_.servers.empty() ? "No servers available" :
            "No servers match these filters";
    } else {
        const auto stats = [](const json& row) {
            const auto hits = row.at("hits").get<std::uint64_t>();
            return std::format("<span>{}</span><span>{}</span><span>{}</span><span>{}</span><span>{}</span><span>{}</span>",
                row.at("wins").get<std::uint64_t>(), row.at("losses").get<std::uint64_t>(),
                row.at("draws").get<std::uint64_t>(), row.at("kills").get<std::uint64_t>(),
                row.at("deaths").get<std::uint64_t>(), hits ? std::format("{:.1f}%",
                    100.0 * row.at("headshots").get<double>() / static_cast<double>(hits)) : "N/A");
        };
        const std::string columns = "<span>Wins</span><span>Losses</span><span>Draws</span>"
                                    "<span>Kills</span><span>Deaths</span><span>HS %</span></div>";
        try {
            if (standings) {
                nav = button("current", "Current");
                if (!a.previous.empty()) nav += button("previous", a.previous);
                nav += button("lifetime", "Lifetime");
                if (!public_lobby(a.endpoint).empty()) nav += button("web", "Website");
                set_text(document_, "directory-title", a.period.empty() ? "Standings" :
                         "Standings / " + markup(a.period == "lifetime" ? "Lifetime" : a.period));
                head = "<div class='directory-row es-muted'><span>Place</span><span class='wide'>Player</span>" + columns;
                int rank = 0;
                for (const auto& row : a.board) {
                    if (rank == 100) break;
                    const int index = rank++;
                    rows += std::format("<div class='directory-row es-raised'><span>{}</span>{}{}</div>",
                        rank, button("player", row.at("name").get<std::string>(), index, "wide es-control"), stats(row));
                }
                if (a.board.is_array() && a.board.empty()) rows = "No results for this period";
            } else {
                const auto& profile = owner ? a.draft : a.player;
                if (!profile.is_null()) {
                    nav = button("copy", "Copy profile link");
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
        if (a.request.valid()) rows = "Loading...";
    }
    set_text(document_, "account-error", markup(a.message));
    set_text(document_, "account-nav", nav);
    set_text(document_, "directory-head", head);
    auto* list = document_->GetElementById("server-list");
    const auto scroll = list->GetScrollTop();
    list->SetInnerRML(rows);
    list->SetScrollTop(scroll);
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
    auto& bots = select("panel-bot-rank");
    for (const auto index : duel_bot_display_order) {
        const auto rank = duel_bot_ids[index];
        bots.Add(std::string(duel_bot_label(rank)), std::string(rank));
    }
    bots.SetValue(std::string(duel_bot_ids.at(menus_.settings_.duel_bot_rank)));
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
    if (value.empty()) return;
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
    if (target.GetId() == "panel-bot-rank") {
        const auto rank = std::ranges::find(duel_bot_ids, value);
        if (rank == duel_bot_ids.end()) return;
        settings.duel_bot_rank = static_cast<int>(rank - duel_bot_ids.begin());
    }
    menus_.save();
}

void PlayerScreens::update_duel_panel()
{
    const auto& result = menus_.duel_list_;
    const auto empty = [](std::string_view value) {
        return std::format("<div class='dh-note es-muted'>{}</div>", value);
    };
    std::string lobbies;
    if (menus_.duel_list_failed_) {
        lobbies = empty("Lobby service unavailable. Refresh to retry.");
    } else if (result.is_null()) {
        lobbies = empty("Loading lobbies...");
    } else {
        const auto& rooms = result.at("rooms");
        for (std::size_t i = 0; i < std::min<std::size_t>(rooms.size(), 8); ++i) {
            try {
                lobbies += lobby_row(rooms[i]);
            } catch (const nlohmann::json::exception&) {
                // Ignore malformed rows.
            }
        }
        if (lobbies.empty()) lobbies = empty("No open lobbies. Host one or enter a code.");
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
    update(0, "panel-lobbies", std::move(lobbies));
    update(1, "panel-stats", std::move(stats));
    update(2, "panel-history", std::move(history));
    update(3, "panel-account", std::move(who));
    if (auto* account_row = document_->GetElementById("panel-account"))
        account_row->SetClass("hidden", !signed_in);
    const bool quick = menus_.quick_host_enabled();
    const bool this_pc = quick && menus_.settings_.duel_friend_server == 1;
    const bool guest_ok = quick && menus_.quick_host_guest_ok();
    for (const auto* id : {"panel-quick-field", "panel-quick-warn", "panel-quick-join-warn"})
        document_->GetElementById(id)->SetClass("hidden", !quick);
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
                : "<span class='es-soft'>Sign in with Discord to host or join Duels.</span>"
                  "<button action='account-sign-in' class='es-primary'>Sign in</button>";
            if (prompt->GetInnerRML() != prompt_rml) prompt->SetInnerRML(prompt_rml);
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
            quick_el->SetInnerRML(quick_rml);
        } else {
            quick_el->SetInnerRML("");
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
    if (auto* logo = document_->GetElementById("brand-logo")) {
        if (ui_.has_asset("local/aimval-logo.png")) {
            logo->SetAttribute("src", "/local/aimval-logo.png");
            logo->SetProperty("display", "inline-block");
        } else {
            logo->SetProperty("display", "none");
        }
    }
    apply_translations();
    set_text(document_, "tb-sens-val", std::format("{:.3f}", menus_.settings_.sensitivity));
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
        set_text(document_, "room-status", status);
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
    if (screen_ == Screen::agent_picker) {
        update_agent_picker();
        return;
    }
    if (screen_ == Screen::creator) {
        update_creator();
        if (auto* panel = document_->GetElementById("workshop-panel")) panel->SetClass("is-hidden", !workshop_open_);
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
        set_text(document_, "verdict", t(verdict_label(result.end_reason)));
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
                    "<span class='record-pill es-raised es-line {} {}'>{}: {}</span>",
                    rank_classes[i], current ? "es-red-wash" : "",
                    t(ranks[i]), result.record_text(*result.best_scores[i]));
            }
        }
        set_text(document_, "records",
                 records.empty() ? std::format("<span class='es-muted'>{}</span>",
                                               t("No rank records yet"))
                                 : records);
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
                return std::format("<span class='record-pill es-raised es-line'>{}: {}</span>",
                                   t(label), value);
            };
            summary = std::format("<div class='records-section'><h2>{}</h2><div class='records-list'>", t("Movement"));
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
                return std::format("<span class='record-pill es-raised es-line'>{}: {}</span>", t(label), value);
            };
            summary += std::format("<div class='records-section'><h2>{}</h2><div class='records-list'>", t("Pre-aim"));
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
                return av::workshop::submit_verified_score(session, origin.account_id, origin.code, origin.published, payload);
            }), started, workshop_session_->token, origin.account_id, origin.code, workshop_score_generation_, std::move(recording)});
    } catch (...) { av::log(av::LogLevel::warning, "Workshop score submission could not start"); }
}

MenuAction PlayerScreens::draw(const av::D3D11Renderer& renderer, Screen screen, bool escape,
                               double fov, bool reflex_available, float combat_report_opacity)
{
    if (screen == Screen::drills) {
        const auto width = renderer.width();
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
    if (std::abs(fov_ - fov) > 1e-6 || reflex_available_ != reflex_available) {
        fov_ = fov;
        reflex_available_ = reflex_available;
        if (screen == Screen::settings) {
            update_ = true;
        }
    }
    auto& context = ui_.context();
    if (screen_ == Screen::creator && screen != Screen::creator) {
        clear_workshop_publish();
        workshop_publish_status_.clear();
        workshop_sign_in_stop_.request_stop();
        workshop_play_stale_ = true;
    }
    if (screen == Screen::creator && escape) workshop_play_stale_ = true;
    if (!document_ || screen != screen_) {
        if (screen_ == Screen::drills && screen != Screen::drills) {
            lobby_motion_reset();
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
        screen_ = screen;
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
        if (screen == Screen::drills) {
            lobby_update_runs_cache_ = true;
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
        document_ = context.LoadDocument(document_name(screen));
        if (!document_) {
            throw std::runtime_error("Could not load AimVal's RmlUi screen");
        }
        if (screen == Screen::drills) initialize_duel_panel();
        if (screen == Screen::servers)
            static_cast<Rml::ElementFormControl*>(document_->GetElementById("directory-code"))
                ->SetValue(menus_.selected_code_);
        document_->AddEventListener("click", this);
        document_->AddEventListener("keydown", this);
        document_->AddEventListener("change", this);
        document_->AddEventListener("blur", this, true);
        creator_hunter_dragging_ = false;
        if (screen == Screen::collection) {
            const auto& capture_view = Menus::lobby_capture_view();
            if (capture_view == "buddies-anonymous" || capture_view == "buddies-locked" || capture_view == "buddies-earned") {
                collection_tab_ = "buddies";
                collection_buddy_weapon_ = "vandal";
                collection_preview_id_ = capture_view == "buddies-earned" ? "radiant" : "none";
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
        }
        apply_motion_classes(document_,
                             menus_.settings_.interface_mode == InterfaceMode::performance);
        if (screen == Screen::agent_picker) {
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
                if (it->recording && ticket && workshop_uploads_.size() < 16) {
                    try {
                        workshop_uploads_.reserve(16);
                        workshop_uploads_.push_back(std::async(std::launch::async,
                            [session = *workshop_session_, code = it->code, ticket = std::move(*ticket), recording = it->recording] {
                                const auto data = recording->to_json();
                                if (!data) throw std::runtime_error("Invalid Workshop recording");
                                av::workshop::upload_run(session, code, ticket, data->dump());
                            }));
                    } catch (...) { av::log(av::LogLevel::warning, "Workshop run upload could not start"); }
                }
                workshop_score_cache_ = WorkshopScoreCache{std::move(response), it->started, it->token, it->account, it->code};
            }
        } catch (...) { av::log(av::LogLevel::warning, "Workshop score submission failed"); }
        it = workshop_submissions_.erase(it);
    }
    if (workshop_play_.valid() && workshop_play_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const bool current = workshop_play_current(workshop_play_stale_, screen == Screen::creator, workshop_open_,
            action_ == MenuAction::none, workshop_play_token_,
            workshop_session_ ? workshop_session_->token : std::string{});
        try {
            auto origin = workshop_play_.get();
            if (current) {
                if (menus_.select_workshop_drill(std::move(origin))) action_ = MenuAction::start;
                else creator_status_ = "Could not play this drill. Please try again.";
            }
        } catch (const std::exception& error) {
            if (current) creator_status_ = std::string("Could not play drill: ") + error.what();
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
    if (!creator_hunter_dragging_ && std::exchange(update_, false)) {
        update_content();
    }
    if (screen == Screen::pause) {
        if (auto* button = document_->GetElementById("btn-change-skin"))
            button->SetProperty("display", menus_.practice_held_key_.empty() ? "none" : "block");
    }
    if (screen == Screen::loading || screen == Screen::connecting) {
        tick_loading_motion();
    } else if (screen == Screen::drills) {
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
    // port: app/valorant-import-ui.js:166-173 @ e2f5531. Once per launch on the lobby,
    // unless turned off.
    if (!import_startup_done_ && screen == Screen::drills &&
        Menus::startup_import() != StartupImport::off) {
        import_startup_done_ = true;
        const bool capture = Menus::startup_import() != StartupImport::launch;
        if (capture || !menus_.ui_prefs_.hide_startup_import) {
            open_import_wizard();
            if (Menus::startup_import() == StartupImport::capture_preview) {
                import_.accounts = discover_valorant_accounts(valorant_config_root(), false);
                if (!import_.accounts.empty()) add_import_files(import_.accounts.front().files);
            }
        }
    }
    if (import_.closing) {
        close_import_wizard();
    } else if (std::exchange(import_.dirty, false)) {
        update_import_wizard();
    }
    const auto available_update = menus_.update_watcher.available();
    if (auto* toast = document_->GetElementById("update-toast")) {
        const bool visible = toast_visible(screen == Screen::drills || screen == Screen::duel_lobby,
            import_.document || playlist_delete_pending_ || playlist_editing_,
            menus_.dismissed_update, available_update);
        toast->SetProperty("display", visible ? "block" : "none");
        if (visible) set_text(document_, "update-toast-text",
                              "AimVal " + markup(*available_update) + " is available.");
    }
    if (auto* updates = document_->GetElementById("nav-updates")) {
        updates->SetInnerRML(available_update ? "Updates <span class='es-red'>●</span>" : "Updates");
        updates->SetAttribute("title", available_update ? "AimVal " + *available_update + " is available" : "Updates");
    }
    // A manual advance or retry can queue a launch before this draw. The old
    // result must not be recorded against the next row while the action waits.
    if (screen == Screen::results && playlist_running_ && !playlist_paused_ &&
        action_ == MenuAction::none && !escape) update_playlist_results();
    if (screen == Screen::drills && std::exchange(update_duel_panel_, false)) update_duel_panel();
    if (screen == Screen::calibration) {
        update_calibration();
    }
    if (error_ != menus_.error_) {
        error_ = menus_.error_;
        set_text(document_, "error", markup(error_));
    }
    if (escape) {
        if (screen == Screen::creator && workshop_open_) {
            if (workshop_scores_open_) { workshop_play_stale_ = true; workshop_scores_code_.clear(); workshop_scores_open_ = false; workshop_scores_pending_.clear(); ++workshop_scores_generation_; creator_status_.clear(); }
            else { clear_workshop_publish(); workshop_publish_status_.clear(); workshop_sign_in_stop_.request_stop(); workshop_open_ = false; workshop_stale_ = true; }
            update_ = true;
        } else if (screen == Screen::pause || screen == Screen::agent_picker) {
            action_ = MenuAction::resume;
        } else if (screen == Screen::results) {
            if (!playlist_paused_) playlist_running_ = false;
            action_ = MenuAction::leave;
        } else if (screen == Screen::duel_summary) {
            menus_.close_duel_summary();
        } else if (screen == Screen::collection || screen == Screen::calibration) {
            menus_.set_screen(screen == Screen::collection && menus_.return_to_ == Screen::pause ? Screen::pause : Screen::drills);
        } else if (screen == Screen::creator || screen == Screen::online) {
            if (!menus_.connecting && !menus_.party_busy) menus_.set_screen(Screen::drills);
        } else if (screen == Screen::servers) {
            menus_.server_back();
        } else if (screen == Screen::duel_lobby) {
            menus_.duel_lobby_action("leave");
        } else if (screen == Screen::duel_setups) {
            if (!menus_.connecting) menus_.set_screen(Screen::creator);
        } else if (screen == Screen::settings) {
            menus_.return_from_settings();
        } else if (screen == Screen::drills) {
            dismiss_lobby_overlay();
        }
    }
    if (screen == Screen::match_overlay) {
        const auto controls = menus_.match_controls();
        auto* scene = document_->GetElementById("overlay-scene");
        scene->SetProperty("display", controls.duel ? "flex" : "none");
        auto* map_controls = document_->GetElementById("overlay-map-controls");
        const bool show_map_picker = controls.host || controls.map_picker;
        map_controls->SetProperty("display", show_map_picker ? "flex" : "none");
        if (show_map_picker) {
            auto* maps = static_cast<Rml::ElementFormControlSelect*>(
                document_->GetElementById("overlay-map"));
            auto* switch_btn = document_->GetElementById("btn-overlay-map");
            const std::string key = std::string(controls.host ? "1:" : "0:") + controls.map +
                ":" + std::to_string(controls.available_maps.size());
            if (maps->GetAttribute<Rml::String>("current-map", "-") != key) {
                maps->SetAttribute("current-map", key);
                maps->RemoveAll();
                if (controls.host) {
                    maps->Add("Random", "random");
                    for (const auto id : av::sim::upstream_map_ids()) {
                        if (id != controls.map) {
                            maps->Add(markup(menus_.map_name(std::string(id))), std::string(id));
                        }
                    }
                    maps->SetValue("random");
                    if (switch_btn) switch_btn->RemoveAttribute("disabled");
                } else if (controls.available_maps.empty()) {
                    const auto label = controls.map.empty()
                        ? std::string("Arena") : menus_.map_name(controls.map);
                    maps->Add(markup(label), controls.map);
                    maps->SetValue(controls.map);
                    if (switch_btn) switch_btn->SetAttribute("disabled", "");
                } else {
                    for (const auto& id : controls.available_maps) {
                        maps->Add(markup(menus_.map_name(id)), id);
                    }
                    maps->SetValue(controls.available_maps.front());
                    if (switch_btn) switch_btn->RemoveAttribute("disabled");
                }
            }
        }
        auto* host = document_->GetElementById("overlay-host");
        host->SetProperty("display", controls.host ? "flex" : "none");
        if (controls.host) {
            set_text(document_, "overlay-pause", controls.paused ? "Resume match" : "Pause match");
        }
        auto* status = document_->GetElementById("overlay-status");
        status->SetProperty("display", controls.status.empty() ? "none" : "block");
        set_text(document_, "overlay-status", markup(controls.status));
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
    ui_.render(int(renderer.width()), int(renderer.height()));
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
    if (event.GetId() == Rml::EventId::Keyup) return;
    if (event.GetId() == Rml::EventId::Mousedown || event.GetId() == Rml::EventId::Mouseup ||
        event.GetId() == Rml::EventId::Mousemove || event.GetId() == Rml::EventId::Mousescroll) return;
    if (event.GetId() == Rml::EventId::Dragstart || event.GetId() == Rml::EventId::Drag
        || event.GetId() == Rml::EventId::Dragend) {
        if (screen_ == Screen::drills) { handle_playlist_drag(event); return; }
        handle_creator_hunter_drag(event);
        return;
    }
    if (event.GetId() == Rml::EventId::Mouseover) {
        if (screen_ == Screen::buy_menu) {
            hover_buy(event.GetTargetElement());
        } else {
            handle_lobby_hover(event.GetTargetElement());
        }
        return;
    }
    if (event.GetId() == Rml::EventId::Focus || event.GetId() == Rml::EventId::Blur ||
        event.GetId() == Rml::EventId::Mouseout) {
        if (screen_ == Screen::drills) {
            auto* target = event.GetTargetElement();
            if (event.GetId() == Rml::EventId::Focus) {
                handle_lobby_hover(target);
            } else if (target) {
                for (auto* el = target; el; el = el->GetParentNode()) {
                    if (!el->HasAttribute("data-preview-map")) continue;
                    const std::string label = el->GetAttribute<Rml::String>("data-preview-map", {});
                    if (label == lobby_hovered_map_) lobby_hovered_map_.clear();
                    break;
                }
            }
        }
        // A blur also commits the active edit below. Returning here used to
        // discard names and numeric edits whenever a player clicked away.
        if (event.GetId() != Rml::EventId::Blur) return;
    }
    if (event.GetId() == Rml::EventId::Keydown) {
        if (screen_ == Screen::drills && event.GetPhase() == Rml::EventPhase::Capture)
            handle_lobby_search_keydown(event);
        else
            handle_keydown(event);
        return;
    }
    if (event.GetId() == Rml::EventId::Change) {
        if (screen_ == Screen::results && event.GetTargetElement() && event.GetTargetElement()->GetId() == "replay-seek") {
            if (!updating_replay_seek_)
                menus_.practice_playback_.seek(menus_.practice_timeline_, event.GetParameter<float>("value", 0));
            return;
        }
        const bool linebreak = event.GetParameter<bool>("linebreak", false);
        auto* target = event.GetTargetElement();
        if (screen_ == Screen::drills && target && target->GetId().starts_with("panel-")) {
            change_duel_panel_control(*target);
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
        if (id == "playlist-import" || id == "ml-search-input" ||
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
            if ((screen_ == Screen::duel_lobby && target->GetId() == "duel-chat-input") ||
                (screen_ == Screen::drills && target->GetId() == "playlist-import")) {
                // Change(linebreak) already handles Enter. A second import would
                // reject the just-populated playlist as nonempty.
            } else if (screen_ == Screen::servers && target->GetId() == "directory-code") {
                directory_action("dir-join");
            } else if (screen_ == Screen::drills && target->GetId() == "profile-name-input") {
                menus_.account_action("account-save-name",
                    static_cast<Rml::ElementFormControl*>(target)->GetValue());
            } else if (screen_ == Screen::drills && target->GetId() == "panel-code") {
                if (menus_.account_signed_in())
                    menus_.duel_lobby_action("join", menus_.duel_panel_code_);
            } else if (!handle_lobby_input(target, true)) {
                handle_input_commit(target, false);
            }
            event.StopPropagation();
        }
        return;
    }
    if (screen_ == Screen::agent_picker) {
        const int n = int(catalog_.agents.size());
        if (n <= 0) {
            return;
        }
        if (key == Rml::Input::KI_N) {
            action_ = MenuAction::resume;
            event.StopPropagation();
        } else if (key == Rml::Input::KI_1 || key == Rml::Input::KI_NUMPAD1) {
            menus_.ui_prefs_.agent = catalog_.agents[0].id;
            menus_.save_ui_prefs();
            action_ = MenuAction::start;
            event.StopPropagation();
        } else if ((key == Rml::Input::KI_2 || key == Rml::Input::KI_NUMPAD2) && n > 1) {
            menus_.ui_prefs_.agent = catalog_.agents[1].id;
            menus_.save_ui_prefs();
            action_ = MenuAction::start;
            event.StopPropagation();
        } else if ((key == Rml::Input::KI_3 || key == Rml::Input::KI_NUMPAD3) && n > 2) {
            menus_.ui_prefs_.agent = catalog_.agents[2].id;
            menus_.save_ui_prefs();
            action_ = MenuAction::start;
            event.StopPropagation();
        } else if ((key == Rml::Input::KI_4 || key == Rml::Input::KI_NUMPAD4) && n > 3) {
            menus_.ui_prefs_.agent = catalog_.agents[3].id;
            menus_.save_ui_prefs();
            action_ = MenuAction::start;
            event.StopPropagation();
        } else if ((key == Rml::Input::KI_5 || key == Rml::Input::KI_NUMPAD5) && n > 4) {
            menus_.ui_prefs_.agent = catalog_.agents[4].id;
            menus_.save_ui_prefs();
            action_ = MenuAction::start;
            event.StopPropagation();
        } else if (key == Rml::Input::KI_LEFT || key == Rml::Input::KI_UP) {
            agent_focus_ = (agent_focus_ + n - 1) % n;
            update_ = true;
            event.StopPropagation();
        } else if (key == Rml::Input::KI_RIGHT || key == Rml::Input::KI_DOWN) {
            agent_focus_ = (agent_focus_ + 1) % n;
            update_ = true;
            event.StopPropagation();
        } else if (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER) {
            menus_.ui_prefs_.agent = catalog_.agents[std::clamp(agent_focus_, 0, n - 1)].id;
            menus_.save_ui_prefs();
            action_ = MenuAction::start;
            event.StopPropagation();
        }
    }
}

void PlayerScreens::handle_click(Rml::Element* element, Rml::Event* event)
{
    const auto action = element->GetAttribute<Rml::String>("action", {});
    if (screen_ == Screen::collection && menus_.return_to_ == Screen::pause &&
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
    if (handle_lobby_action(action, element)) {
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
    } else if (action == "change-skin" && screen_ == Screen::pause && !menus_.practice_held_key_.empty()) {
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
        menus_.error({});
        menus_.set_screen(Screen::online);
    } else if (screen_ == Screen::servers && action.starts_with("dir-")) {
        directory_action(action, index);
    } else if (action == "servers") {
        menus_.duel_lobby_action("servers");
    } else if (action == "online-back") {
        if (!menus_.party_busy) menus_.set_screen(Screen::online);
    } else if (action == "join-server") {
        if (!menus_.account_signed_in()) {
            menus_.account_action("account-sign-in");
            return;
        }
        if (screen_ == Screen::servers)
            static_cast<Rml::ElementFormControl*>(document_->GetElementById("directory-code"))
                ->SetValue(element->GetAttribute<Rml::String>("code", {}));
        menus_.duel_lobby_action("join", element->GetAttribute<Rml::String>("code", {}));
    } else if (action == "panel-join") {
        if (!menus_.account_signed_in() && !menus_.guest_can_join(menus_.duel_panel_code_)) {
            menus_.account_action("account-sign-in");
            return;
        }
        menus_.duel_lobby_action("join", menus_.duel_panel_code_);
    } else if (action == "panel-refresh") {
        menus_.refresh_duel_panel();
    } else if (action == "panel-host" || action == "panel-solo") {
        if (action == "panel-host" && !menus_.account_signed_in()) {
            menus_.account_action("account-sign-in");
            return;
        }
        action_ = menus_.launch_panel_duel(action == "panel-solo");
    } else if (action == "panel-quick-host") {
        menus_.start_quick_host();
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
    } else if (action == "send-chat") {
        send_lobby_chat();
    } else if (action == "ready-party") {
        menus_.duel_lobby_action("ready", menus_.duel_identity_name());
    } else if (action == "host-pvp" || action == "host-duels" ||
               action == "host-solo" || action == "join-room") {
        if (menus_.connecting || menus_.party_busy) return;
        if ((action == "host-duels" || action == "join-room") && !menus_.account_signed_in()) {
            menus_.account_action("account-sign-in");
            return;
        }
        const auto value = [&](const char* id) {
            auto* field = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById(id));
            return field ? field->GetValue() : std::string{};
        };
        if (action == "join-room") {
            menus_.duel_lobby_action("join", value("room-code"));
        } else {
            menus_.room_request = {{}, value("room-map"), action == "host-pvp" ? "pvp" : "duels",
                                   action == "host-solo" ? value("room-rank") : std::string{},
                                   action != "host-pvp" ? value("room-weapon") : std::string{}};
            if (action == "host-duels") {
                menus_.duel_lobby_action("host");
            } else {
                action_ = MenuAction::connect;
            }
        }
    } else if (action == "duel-setups") {
        menus_.error({});
        menus_.set_screen(Screen::duel_setups);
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
        if (const auto available = menus_.update_watcher.available()) menus_.dismissed_update = *available;
    } else if (action == "update-restart") {
        action_ = MenuAction::update_restart;
    } else if (action == "updates") {
        menus_.dismissed_update.clear();
        // With a pending update, show the restart prompt instead of opening old notes.
        if (!menus_.update_watcher.available() && !open_updates_notes(running_build_version(av::executable_folder()))) {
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
    } else if (action == "overlay-settings") {
        menus_.request_match_overlay(MatchOverlayAction::settings);
    } else if (action == "overlay-leave") {
        menus_.request_match_overlay(MatchOverlayAction::leave);
    } else if (action == "overlay-pause") {
        menus_.request_match_overlay(menus_.match_controls().paused
            ? MatchOverlayAction::unpause : MatchOverlayAction::pause);
    } else if (action == "overlay-map") {
        auto* switch_btn = document_->GetElementById("btn-overlay-map");
        if (switch_btn && switch_btn->HasAttribute("disabled")) return;
        auto* maps = static_cast<Rml::ElementFormControl*>(document_->GetElementById("overlay-map"));
        menus_.request_match_overlay(MatchOverlayAction::change_map, maps->GetValue());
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
        menus_.request_buy(element->GetAttribute<Rml::String>("item", {}));
    } else if (action == "buy-close") {
        menus_.request_buy_close();
    } else if (action == "resume") {
        action_ = MenuAction::resume;
    } else if (action == "finish") {
        action_ = MenuAction::finish;
    } else if (action == "retry") {
        action_ = MenuAction::start;
    } else if (action == "leave") {
        if (menus_.connecting || menus_.party_busy) return;
        if (screen_ == Screen::settings || screen_ == Screen::collection || screen_ == Screen::calibration) {
            menus_.set_screen(screen_ == Screen::collection && menus_.return_to_ == Screen::pause ? Screen::pause : Screen::drills);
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

bool PlayerScreens::message(unsigned msg, std::uintptr_t wp, std::intptr_t lp)
{
    if (msg == WM_KILLFOCUS) creator_fly_keys_ = 0;
    if (!document_ || (screen_ != menus_.screen_ && screen_ != Screen::match_overlay &&
                        screen_ != Screen::buy_menu)) {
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
    return ui_.process_message(menus_.window_, msg, wp, lp);
}

std::string PlayerScreens::buy_icon(std::string_view id) const
{
    const auto icon = resolve_equipment_icon(id, [&](std::string_view path) {
        return has_asset(path);
    });
    return icon.empty() ? std::string{} : "/" + icon;
}

namespace {

std::string buy_number(double value)
{
    auto text = std::format("{:.2f}", value);
    while (text.back() == '0') text.pop_back();
    if (text.back() == '.') text.pop_back();
    return text;
}

std::string buy_bar(std::string_view label, const std::string& value, double fill)
{
    return std::format(
        "<div class='buy-bar'><span class='es-muted'>{}</span><span>{}</span></div>"
        "<div class='buy-track'><div style='width: {:.1f}%;'></div></div>",
        label, value, std::clamp(fill, 0.0, 1.0) * 100);
}

}

std::string PlayerScreens::buy_detail(const std::string& id, const BuyState& state) const
{
    const bool armor = av::sim::buy_is_armor(id);
    auto html = std::format("<div class='buy-dname'>{}</div><div class='buy-dcat es-muted'>{}</div>",
                            markup(av::sim::buy_name(id)), av::sim::buy_category(id));
    if (const auto icon = buy_icon(id); !icon.empty()) {
        html += std::format("<div class='buy-dicon'><img src='{}' style='max-width: {}px; "
                            "max-height: 56px;'/></div>", markup(icon), armor ? 56 : 116);
    }
    const auto& data = menus_.buy_data();
    if (armor) {
        const auto& values = data.at("armor").at(id);
        const double points = values.at(0), absorb = values.at(1), pool = values.at(2);
        html += buy_bar("Armor value", std::format("{} points", buy_number(points)), points / 50);
        html += buy_bar("Damage absorbed", std::format("{}%", std::lround(absorb * 100)), absorb);
        html += std::format("<div class='buy-note es-muted'>{}</div>", pool > 0
            ? std::format("Armor takes damage first; 3 s after leaving combat it refills from a "
                          "{}-point regeneration pool.", buy_number(pool))
            : std::format("Armor absorbs {}% of each hit and breaks after absorbing {} points.",
                          std::lround(absorb * 100), buy_number(points)));
    } else if (data.at("weapons").contains(id)) {
        const auto& stats = data.at("weapons").at(id);
        const double rate = stats.at("fireRatePerSecond"), magazine = stats.at("magazineSize");
        const double run = stats.at("baseRunSpeedMetersPerSecond");
        const int pellets = stats.at("pelletsPerShot");
        const auto& ranges = stats.at("damageByDistance");
        const double body = ranges.at(0).at("body");
        html += buy_bar("Fire rate", std::format("{} /s", buy_number(rate)), rate / 16);
        html += buy_bar("Body damage",
            pellets > 1 ? std::format("{}x{}", std::lround(body), pellets)
                        : std::format("{}", std::lround(body)), body * pellets / 150);
        html += buy_bar("Magazine", std::format("{} rounds", buy_number(magazine)), magazine / 50);
        html += buy_bar("Run speed", std::format("{:.2f} m/s", run), run / 5.74);
        html += std::format("<div class='buy-bar'><span class='es-muted'>Reload</span>"
                            "<span>{} s</span></div>",
                            buy_number(stats.at("reloadSeconds")));
        html += "<div class='buy-table'><div class='buy-row es-muted'>"
                "<span class='buy-range'>Range</span><span>Head</span><span>Body</span>"
                "<span>Legs</span></div>";
        for (const auto& band : ranges) {
            html += std::format(
                "<div class='buy-row'><span class='buy-range'>{}-{}</span>"
                "<span class='es-red'>{}</span><span>{}</span><span class='es-muted'>{}</span></div>",
                buy_number(band.at("startMeters")), buy_number(band.at("endMeters")),
                std::lround(band.at("head").get<double>()),
                std::lround(band.at("body").get<double>()),
                std::lround(band.at("legs").get<double>()));
        }
        html += "</div>";
        if (pellets > 1) {
            html += std::format("<div class='buy-note es-muted'>Damage per pellet; {} pellets "
                                "per shot</div>", pellets);
        }
    }
    const bool owned = id == (armor ? state.armor : state.gun);
    html += std::format("<div class='buy-dfoot {}'>{}</div>", owned ? "es-owned" : "es-muted",
        owned ? (armor ? "Already equipped" : "Using this one")
              : (armor ? "Click a slot to equip" : "Click a slot to switch"));
    return html;
}

void PlayerScreens::fit_buy_stage(unsigned width, unsigned height)
{
    auto* stage = document_->GetElementById("buy-stage");
    if (!stage) return;
    const double fit = std::min(width / 1116.0, height / 677.0);
    const double scale = fit > 0 ? std::min(fit, std::max(fit * .75, .85)) : 1;
    stage->SetProperty("transform", std::format("scale({:.4f})", scale));
}

void PlayerScreens::hover_buy(Rml::Element* element)
{
    while (element && !element->HasAttribute("item")) element = element->GetParentNode();
    if (!element) return;
    const auto id = element->GetAttribute<Rml::String>("item", {});
    if (id == buy_hover_) return;
    buy_hover_ = id;
    set_text(document_, "buy-detail", buy_detail(id, menus_.buy_state()));
}

void PlayerScreens::update_buy_menu()
{
    const auto state = menus_.buy_state();
    fit_buy_stage(buy_size_[0], buy_size_[1]);
    if (buy_menu_drawn_ && *buy_menu_drawn_ == state) return;
    buy_menu_drawn_ = state;
    constexpr std::array<std::array<int, 2>, 5> columns{
        {{20, 136}, {174, 200}, {379, 225}, {609, 205}, {832, 122}}};
    std::string html;
    const auto head = [&](std::string_view title, int x, int y, int width) {
        html += std::format("<div class='buy-head es-muted' style='left: {}px; top: {}px; "
                            "width: {}px;'>{}</div>", x, y, width, title);
    };
    int previous = -1;
    for (const auto& group : av::sim::buy_groups()) {
        const auto [x, width] = columns[static_cast<std::size_t>(group.column)];
        const bool split = group.column == 1 || group.column == 3;
        const bool lower = group.column == previous;
        previous = group.column;
        head(group.title, x, lower ? 345 : 8, width);
        const double top = lower ? 373 : 37;
        const double bottom = split && !lower ? 335 : 630;
        const auto count = static_cast<double>(group.items.size());
        const double height = (bottom - top - 6 * (count - 1)) / count;
        double y = top;
        for (const auto item : group.items) {
            const std::string id(item);
            const bool armor = group.column == 4;
            const bool owned = id == (armor ? state.armor : state.gun);
            const bool original =
                id == (armor ? state.original.armor : state.original.gun);
            html += std::format(
                "<button action='{}' item='{}' class='buy-tile{}' style='left: {}px; "
                "top: {:.1f}px; width: {}px; height: {:.1f}px;'>",
                armor ? "buy-armor" : "buy-weapon", id, owned ? " es-owned-wash" : "",
                x, y, width, height);
            if (const auto icon = buy_icon(id); !icon.empty()) {
                html += std::format(
                    "<div class='buy-icon-box{}'><img src='{}' style='max-width: {:.0f}px; "
                    "max-height: {:.0f}px;'/></div>", armor ? " gear" : "", markup(icon),
                    width * (armor ? .46 : .76), height * (armor ? .46 : .44));
            }
            if (owned || original) {
                html += "<div class='buy-chips'>";
                if (owned) {
                    html += std::format("<div class='es-owned-chip'>{}</div>",
                                        armor ? "Equipped" : "In use");
                }
                if (original) html += "<div class='buy-orig'>Default</div>";
                html += "</div>";
            }
            html += std::format("<div class='buy-name'>{}</div></button>",
                                markup(av::sim::buy_name(id)));
            y += height + 6;
        }
    }
    head("Details", 966, 8, 144);
    const auto shown = buy_hover_.empty()
        ? (av::sim::buy_is_gun(state.gun) ? state.gun : std::string("vandal")) : buy_hover_;
    html += std::format("<div id='buy-detail'>{}</div><div class='buy-line'></div>",
                        buy_detail(shown, state));
    if (!state.notice.empty()) {
        html += std::format("<div class='buy-foot single es-red'><span>{}</span></div>", markup(state.notice));
    } else if (state.carry.empty()) {
        html += std::format(
            "<div class='buy-foot single es-muted'><span>Buying a gun resumes play. "
            "Armor keeps the menu open. [{}] or Esc closes.</span></div>", markup(state.key));
    } else {
        html += std::format(
            "<div class='buy-foot es-muted'><span class='es-text'>{}</span><span>Buying a gun "
            "resumes play. Armor keeps the menu open. [{}] or Esc closes.</span>"
            "</div>", markup(state.carry), markup(state.key));
    }
    set_text(document_, "buy-stage", html);
}

}
