#include "player_screens.hpp"
#include "player_settings.hpp"

#include "av/core/json.hpp"

#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Elements/ElementFormControl.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <format>
#include <map>
#include <random>
#include <stdexcept>
#include <string_view>

namespace aimval {
namespace {

std::string run_date(std::int64_t millis)
{
    if (millis <= 0) return "Date unavailable";
    const auto seconds = static_cast<std::time_t>(millis / 1000);
    std::tm date{};
#ifdef _WIN32
    if (localtime_s(&date, &seconds) != 0) return "Date unavailable";
#else
    if (!localtime_r(&seconds, &date)) return "Date unavailable";
#endif
    char text[32]{};
    if (!std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &date)) return "Date unavailable";
    return text;
}

std::string run_facts(const av::sim::PlaylistRun& run)
{
    return std::format("{}   /   {}:{:02} elapsed   /   {}{}",
        run_date(run.at), run.secs / 60, run.secs % 60,
        av::sim::playlist_plural(static_cast<int>(run.items.size()), "drill"),
        run.partial() ? "   /   Partial run" : "");
}

// Picks here are restricted to preset seconds or the fixed lobby rank IDs.
std::string row_step(std::size_t index, std::string_view action, std::string_view label,
                     std::string_view text, std::string_view style,
                     std::string_view previous, std::string_view next)
{
    return std::format(
        "<div class='ml-step'>"
        "<button action='{}' value='{}' pick='{}' class='ml-step-btn es-muted' aria-label='Previous value' {}><span class='menu-chevron menu-chevron-left' aria-hidden='true'></span></button>"
        "<div class='ml-step-txt'><span class='ml-step-val {}'>{}</span>"
        "<span class='ml-step-cap es-muted'>{}</span></div>"
        "<button action='{}' value='{}' pick='{}' class='ml-step-btn es-muted' aria-label='Next value' {}><span class='menu-chevron' aria-hidden='true'></span></button>"
        "</div>",
        action, index, previous, previous.empty() ? "disabled" : "",
        style, text, label, action, index, next, next.empty() ? "disabled" : "");
}

} // namespace

void PlayerScreens::leave_playlist_history()
{
    playlist_pending_scroll_.reset();
    playlist_restore_scroll_ = true;
    if (playlist_summary_) playlist_summary_.reset();
    else playlist_history_open_ = false;
    document_->GetElementById("playlist-stage")->SetScrollTop(0);
}

void PlayerScreens::update_playlist_history(const av::sim::Playlist& playlist)
{
    std::string stage = "<div class='playlist-list'>";
    std::string title = markup(playlist.name) + " history";
    std::string facts;
    const auto points = [](const av::sim::PlaylistRun& run) {
        const auto total = run.total();
        return total ? format_score(*total, false) + " pts" : std::string{};
    };
    if (playlist_summary_) {
        const auto& run = *playlist_summary_;
        title = markup(run.name.empty() ? playlist.name : run.name);
        if (!playlist_history_open_) title += run.partial() ? " ended" : " done";
        facts = std::format("<span>{}</span><b class='es-text'>{}</b>", run_facts(run), points(run));
        for (std::size_t i = 0; i < run.items.size(); ++i) {
            const auto& item = run.items[i];
            const auto entry = lobby_by_code_.find(item.code);
            const auto thumb = entry == lobby_by_code_.end() ? std::string{} : playlist_art(entry->second);
            const auto image = thumb.empty() ? std::string{} :
                std::format("<img class='playlist-thumb' src='{}'/>", thumb);
            const auto& name = item.name.empty() ? item.code : item.name;
            std::string status;
            if (item.scores.empty()) status = item.skipped ? "Skipped" : "Not played";
            else if (item.rounds > 1) status = std::format("{}/{} rounds", item.scores.size(), item.rounds);
            else status = av::sim::playlist_plural(static_cast<int>(item.scores.size()), "round");
            if (item.skipped && !item.scores.empty()) status += " / Remaining rounds skipped";
            if (entry == lobby_by_code_.end()) status += " / Drill unavailable";
            const auto score_text = [&](double value) {
                return item.timed ? std::format("{:.2f}s", value) : format_score(value, false) + " pts";
            };
            const auto best = item.best();
            const auto missing = item.timed ? "No clear" : "No score";
            std::string attempts;
            if (item.scores.size() > 1) {
                for (std::size_t r = 0; r < item.scores.size(); ++r) {
                    const auto value = item.scores[r];
                    attempts += std::format("<span>R{}  {}</span>", r + 1, value ? score_text(*value) : missing);
                }
                attempts = "<div class='playlist-attempts es-soft'>" + attempts + "</div>";
            }
            std::string result;
            if (best) result = (item.scores.size() > 1 ? "Best " : "") + score_text(*best);
            else if (!item.scores.empty()) result = missing;
            stage += std::format(
                "<div class='playlist-row'><span class='playlist-num'>{}</span>"
                "<div class='playlist-thumb-box'>{}</div><div class='playlist-info'>"
                "<div class='playlist-name'>{}</div><div class='playlist-sub'>{}</div>{}</div>"
                "<b class='es-text'>{}</b></div>",
                i + 1, image, name.empty() ? "Unknown drill" : markup(name), status, attempts, result);
        }
    } else if (const auto history = playlist_runs_.find(playlist.id); history != playlist_runs_.end()) {
        for (std::size_t i = 0; i < history->second.size(); ++i) {
            const auto& run = history->second[i];
            stage += std::format(
                "<button action='pl-run' index='{}' class='playlist-row es-control'>"
                "<div class='playlist-info'><div class='playlist-name'>{}</div>"
                "<div class='playlist-sub'>{}</div></div><b class='es-text'>{}</b>"
                "<span class='es-soft'>View results &gt;</span></button>",
                i, markup(run.name.empty() ? playlist.name : run.name), run_facts(run), points(run));
        }
    } else {
        stage += "<div class='playlist-empty es-muted'>No saved runs yet.</div>";
    }
    set_text(document_, "playlist-stage", stage + "</div>");
    if (playlist_restore_scroll_) {
        playlist_pending_scroll_ = playlist_history_scroll_;
        playlist_restore_scroll_ = false;
    }
    set_text(document_, "playlist-foot", std::format(
        "<div class='ml-who'><div class='ml-title-row'><h1 class='es-text'>{}</h1></div>"
        "<div class='ml-facts es-muted'>{}</div></div>"
        "<div class='ml-act'><button action='pl-summary-back' class='es-control'>{}</button></div>",
        title, facts, playlist_summary_ && playlist_history_open_ ? "Back to history" : "Back to playlist"));
}

void PlayerScreens::update_playlists()
{
    const bool active = lobby_picks_.map == "Playlists";
    document_->GetElementById("playlist-stage")->SetClass("hidden", !active);
    document_->GetElementById("playlist-foot")->SetClass("hidden", !active);
    document_->GetElementById("ml-plan-img")->SetClass("hidden", active);
    document_->GetElementById("ml-foot")->SetClass("hidden", active);
    if (!active) {
        playlist_pending_scroll_.reset();
        playlist_summary_.reset();
        playlist_history_open_ = false;
        return;
    }
    ensure_playlist_elements_registered();

    auto current = std::ranges::find(playlists_, playlist_selected_, &av::sim::Playlist::id);
    if (current == playlists_.end() && !playlists_.empty()) {
        current = playlists_.begin();
        playlist_selected_ = current->id;
    }
    std::string list;
    auto query = lobby_search_;
    std::ranges::transform(query, query.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto best_total = [&](const std::string& id) {
        std::optional<double> best;
        if (const auto history = playlist_runs_.find(id); history != playlist_runs_.end()) {
            for (const auto& run : history->second) {
                if (const auto total = run.total(); total && (!best || *total > *best)) best = total;
            }
        }
        return best;
    };
    for (const auto& p : playlists_) {
        auto name = p.name;
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!query.empty() && name.find(query) == std::string::npos) continue;
        const auto best = best_total(p.id);
        const bool on = p.id == playlist_selected_;
        list += std::format(
            "<button action='pl-select' value='{}' aria-pressed='{}' class='ml-row'><div class='ml-row-info'>"
            "<div class='ml-row-title {}'>{}</div>"
            "<div class='ml-row-sub {}'><span>{}</span><span>{} min</span></div>"
            "</div>{}</button>",
            p.id, on ? "true" : "false",
            on ? "es-text" : "es-soft", markup(p.name),
            on ? "es-soft" : "es-dim",
            av::sim::playlist_plural(static_cast<int>(p.items.size()), "drill"),
            av::sim::playlist_minutes(p, lobby_by_code_, lobby_tweaks_),
            best ? std::format("<span class='ml-row-right es-soft'>{}</span>", format_score(*best, false)) : std::string{});
    }
    set_text(document_, "ml-list", list);
    set_text(document_, "ml-tabs", {});

    if (current == playlists_.end()) {
        set_text(document_, "playlist-stage", "<div class='playlist-empty'><h2>No playlists yet</h2></div>");
        set_text(document_, "playlist-foot", {});
        return;
    }
    if (playlist_summary_ || playlist_history_open_) {
        update_playlist_history(*current);
        return;
    }
    std::string stage = playlist_picking_ ? "<h2>Add drill</h2>" : "<h2>Drill order</h2>";
    stage += "<div class='playlist-list'>";
    if (playlist_picking_) {
        stage += "<button action='pl-pick-done' class='es-control'>Done</button>";
        if (current->items.empty())
            stage += "<input id='playlist-import' class='es-input' placeholder='Paste playlist code and press Enter'/>";
        if (playlist_pick_map_.empty()) {
            std::map<std::string, int> maps;
            for (const auto& g : lobby_groups_) {
                if (const auto entry = lobby_by_code_.find(g.code); entry != lobby_by_code_.end()) ++maps[entry->second.mapLabel];
            }
            int index = 0;
            for (const auto& [map, count] : maps) {
                stage += std::format("<button action='pl-pick-map' value='{}' class='playlist-row es-control'>{}</button>",
                                     index++, std::format("{} ({})", markup(map), count));
            }
        } else {
            stage += "<button action='pl-pick-map' value='' class='es-control'>All maps</button>";
            for (const auto& g : lobby_groups_) {
                const auto entry = lobby_by_code_.find(g.code);
                if (entry == lobby_by_code_.end() || entry->second.mapLabel != playlist_pick_map_) continue;
                const bool chosen = std::ranges::any_of(current->items, [&](const auto& i) { return i.code == g.code; });
                stage += std::format("<button action='pl-add' value='{}' class='playlist-row es-control'>{} {}</button>",
                                     g.code, markup(g.name), chosen ? "Remove" : "Add");
            }
        }
    } else {
        const std::string grip_src = ensure_tool_icon_png(lobby_cache_dir(), "grip");
        for (std::size_t i = 0; i < current->items.size(); ++i) {
            const auto& item = current->items[i];
            const auto it = lobby_by_code_.find(item.code);
            const bool found = it != lobby_by_code_.end();
            const std::string title = found ? it->second.name : std::string("Missing drill");
            std::string sub;
            if (found) {
                if (!it->second.mapLabel.empty() && !it->second.typeLabel.empty()) {
                    sub = std::format("{} · {}", it->second.mapLabel, it->second.typeLabel);
                } else {
                    sub = !it->second.mapLabel.empty() ? it->second.mapLabel : it->second.typeLabel;
                }
            } else {
                sub = item.code;
            }
            const std::string thumb = found ? playlist_art(it->second) : std::string{};
            const std::string thumb_html = thumb.empty()
                ? "<div class='playlist-thumb-box'></div>"
                : std::format("<div class='playlist-thumb-box'><menu-clip class='playlist-thumb' still='{}' "
                              "aria-hidden='true'/></div>", thumb);
            std::string controls;
            if (const auto* drill = found ? cached_lobby_drill(it->second) : nullptr) {
                const auto rank = lobby_ranks_.find(item.code);
                const auto info = av::sim::drill_rank_info(drill->doc, it->second.type, it->second.fullName,
                    rank == lobby_ranks_.end() ? std::string{} : rank->second);
                const auto& ranks = av::sim::lobby_rank_ids;
                const auto picked = std::ranges::find(ranks, info.rank);
                if (info.eligible && picked != ranks.end()) {
                    controls += row_step(i, "pl-rank", "Enemy rank",
                        info.rank == "off" ? "Off" : av::sim::lobby_rank_name(info.rank), "es-rank-" + info.rank,
                        picked == ranks.begin() ? "" : *(picked - 1),
                        picked + 1 == ranks.end() ? "" : *(picked + 1));
                }
                const auto tweaks = lobby_tweaks_.find(item.code);
                const int lobby_secs = tweaks == lobby_tweaks_.end() ? 0 : tweaks->second.seconds;
                if (const auto len = av::sim::playlist_length(drill->doc.rules.duration, lobby_secs, item.secs)) {
                    const auto pick = [&](int seconds) {
                        if (seconds == len->current) return std::string{};
                        return std::to_string(seconds == len->base ? 0 : seconds);
                    };
                    const bool follows = len->current == len->base;
                    controls += row_step(i, "pl-len", follows ? "Lobby length" : "This playlist",
                        std::format("{} sec", len->current), follows ? "es-text" : "es-red-2",
                        pick(len->shorter), pick(len->longer));
                }
            }
            if (found && playlist_editing_)
                controls += std::format("<button action='pl-copy' value='{}' class='es-control'>Duplicate</button>", i);
            if (!controls.empty()) controls = "<div class='playlist-picks'>" + controls + "</div>";
            const auto play = found
                ? std::format("<button action='pl-play' value='{}' class='es-control'>Play once</button>", i)
                : std::string{};
            stage += std::format(
                "<div class='playlist-row {}' data-pl-index='{}'>"
                "<span class='playlist-grip' data-pl-index='{}'><img class='playlist-grip-ic' src='/{}'/></span>"
                "<span class='playlist-num'>{}</span>"
                "{}"
                "<div class='playlist-info'><div class='playlist-name'>{}</div><div class='playlist-sub'>{}</div>{}</div>"
                "<div class='playlist-actions'><div class='playlist-step'>"
                "<button action='pl-less' value='{}' class='playlist-step-btn'><span>-</span></button>"
                "<span class='playlist-step-val'>{}</span>"
                "<button action='pl-more' value='{}' class='playlist-step-btn'><span>+</span></button>"
                "</div>{}</div>"
                "<button action='pl-remove' value='{}' class='playlist-rm'><span>\u00d7</span></button>"
                "</div>",
                found ? "" : "is-gone", i, i, grip_src, i + 1, thumb_html,
                markup(title), markup(sub), controls,
                i, av::sim::playlist_plural(item.rounds, "round"), i, play, i);
        }
        stage += std::format(
            "<button action='pl-pick' class='playlist-addrow'>{}</button>",
            current->items.empty() ? "+ Add your first drill" : "+ Add drill");
    }
    stage += "</div>";
    auto* stage_element = document_->GetElementById("playlist-stage");
    const float scroll = playlist_restore_scroll_ ? playlist_list_scroll_ : stage_element->GetScrollTop();
    set_text(document_, "playlist-stage", stage);
    playlist_pending_scroll_ = scroll;
    playlist_restore_scroll_ = false;
    const std::string go_src = ensure_tool_icon_png(lobby_cache_dir(), "go");
    if (playlist_running_ && playlist_paused_ && current->id == playlist_run_id_) {
        set_text(document_, "playlist-foot", std::format(
            "<div class='ml-who'><div class='ml-title-row'><h1 class='es-text'>{}</h1></div>"
            "<div class='ml-facts es-muted'><span>Paused</span>"
            "<button action='pl-history' class='es-control'>History</button></div></div>"
            "<div class='ml-act'>"
            "<button action='pl-cancel' class='es-control'>Stop</button>"
            "<button action='pl-skip' class='es-control'>Skip drill</button>"
            "<button action='pl-finish' class='es-control'>Finish</button>"
            "<button action='pl-resume' class='ml-go es-primary'><img class='ml-go-ic' src='/{}'/><span>Resume</span></button></div>",
            markup(current->name), go_src));
        return;
    }
    int rounds = 0;
    for (const auto& item : current->items) rounds += item.rounds;
    std::string name = playlist_editing_
        ? "<input id='playlist-name' type='text' class='ml-rename-input es-raised es-red-line es-text' maxlength='40'/>"
        : std::format("<h1 class='es-text'>{}</h1>", markup(current->name));
    std::string facts = std::format(
        "<span>{}</span><span>{}</span><span>about {} min</span>",
        av::sim::playlist_plural(static_cast<int>(current->items.size()), "drill"),
        av::sim::playlist_plural(rounds, "round"),
        av::sim::playlist_minutes(*current, lobby_by_code_, lobby_tweaks_));
    if (const auto best = best_total(current->id)) {
        facts += std::format("<span class='playlist-best'><span>Best</span><b class='es-text'>{}</b></span>",
                             format_score(*best, false));
    }
    if (!playlist_editing_ && !playlist_picking_)
        facts += "<button action='pl-history' class='es-control'>History</button>";
    const auto foot = std::format(
        "<div class='ml-who'><div class='ml-title-row'>{}</div><div class='ml-facts es-muted'>{}</div></div>"
        "<div class='ml-act'><button action='pl-edit' class='es-control'>{}</button>"
        "<button action='pl-share' class='es-control'>Share code</button><button action='pl-delete' class='es-control'>{}</button>"
        "<button action='pl-auto' class='es-control'>Auto next: {}</button><button action='pl-shuffle' class='es-control'>Shuffle: {}</button>"
        "<button action='pl-start' class='ml-go es-primary'><img class='ml-go-ic' src='/{}'/><span>Start playlist</span></button></div>",
        name, facts,
        playlist_editing_ ? "Done" : "Edit", playlist_delete_pending_ ? "Confirm delete" : "Delete",
        current->autoNext ? "On" : "Off", current->shuffle ? "On" : "Off", go_src);
    set_text(document_, "playlist-foot", foot);
    if (auto* input = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("playlist-name"))) {
        input->SetValue(current->name);
    }
}

void PlayerScreens::launch_playlist_round()
{
    if (!sync_lobby_launch_config(&playlist_queue_[playlist_index_])) {
        // A Creator drill may have been removed while the run was paused.
        playlist_paused_ = true;
        menus_.set_screen(Screen::drills);
        return;
    }
    playlist_recorded_ = false;
    playlist_card_hidden_ = false;
    action_ = MenuAction::start;
}

void PlayerScreens::retry_playlist_round()
{
    if (!playlist_recorded_ || action_ != MenuAction::none) return;
    auto& scores = playlist_scores_[playlist_index_].scores;
    if (!scores.empty()) scores.pop_back();
    launch_playlist_round();
}

void PlayerScreens::advance_playlist()
{
    if (!playlist_running_ || action_ != MenuAction::none) return;
    if (av::sim::playlist_advance(playlist_queue_, playlist_index_, playlist_round_)) {
        launch_playlist_round();
        return;
    }
    playlist_running_ = false;
    playlist_selected_ = playlist_run_id_;
    playlist_history_open_ = false;
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto at = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - playlist_started_).count();
    // The just-finished run remains inspectable even if saving fails. Do not
    // replace an unreadable profile or advertise an unsaved run in History.
    playlist_summary_ = av::sim::PlaylistRun{playlist_run_name_, at, seconds, std::move(playlist_scores_)};
    if (auto* stage = document_->GetElementById("playlist-stage")) stage->SetScrollTop(0);
    try {
        const auto file = lobby_data_dir() / "es-playlist-runs-v1.json";
        nlohmann::json runs = nlohmann::json::array();
        if (std::filesystem::exists(file)) {
            runs = av::read_json(file);
            if (!runs.is_array()) throw std::runtime_error("Invalid playlist history");
        }
        runs.insert(runs.begin(), av::sim::playlist_run_json(playlist_selected_, *playlist_summary_));
        if (runs.size() > 200) runs.erase(runs.begin() + 200, runs.end());
        save_player_json(file, runs);
        playlist_runs_ = av::sim::playlist_history(runs);
    } catch (const std::exception& error) { menus_.error(error.what()); }
    lobby_picks_.map = "Playlists";
    menus_.set_screen(Screen::drills);
    update_ = true;
}

void PlayerScreens::update_playlist_results()
{
    if (!playlist_running_ || screen_ != Screen::results) return;
    ensure_playlist_elements_registered();
    if (!playlist_recorded_) {
        const auto& result = menus_.result_;
        auto& row = playlist_scores_[playlist_index_];
        const auto& code = playlist_queue_[playlist_index_].code;
        if (row.code.empty()) {
            // The standalone result capture bypasses the playlist Start action.
            const auto entry = lobby_by_code_.find(code);
            row.code = code;
            row.name = entry == lobby_by_code_.end() ? code : entry->second.name;
            row.timed = entry != lobby_by_code_.end() && entry->second.timeBased;
            row.rounds = playlist_queue_[playlist_index_].rounds;
        }
        const bool timed = row.timed;
        std::vector<std::string> codes{code};
        for (const auto& group : lobby_groups_) {
            if (std::ranges::none_of(group.versions, [&](const auto& v) { return v.code == code; })) continue;
            for (const auto& v : group.versions) if (v.code != code) codes.push_back(v.code);
            break;
        }
        std::optional<double> score;
        if (result.saved_run) {
            const auto record = av::sim::playlist_record_result(playlist_drill_runs_, codes, timed, *result.saved_run);
            if (!record) {
                menus_.error("No new result for this playlist round. Resume or skip the drill.");
                menus_.set_screen(Screen::drills);
                return;
            }
            playlist_prior_best_ = record->priorBest;
            score = record->value;
        } else {
            // A manual finish can be incomplete. An unsaved score may still
            // appear in the summary, but cannot establish a persistent best.
            playlist_prior_best_.reset();
            if (!result.end_reason.empty()) {
                score = timed ? (result.end_reason == "cleared" ? std::optional(result.seconds) : std::nullopt)
                              : result.score;
            }
        }
        row.scores.push_back(score);
        playlist_recorded_ = true;
        playlist_card_hidden_ = false;
        playlist_deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    }
    const double seconds = Menus::lobby_capture_view() == "playlist-result" ? 2.5 :
        av::sim::playlist_remaining(playlist_deadline_, std::chrono::steady_clock::now(), menus_.replay_open_, replay_opened_);
    const auto remaining = std::max(0, static_cast<int>(std::ceil(seconds)));
    const double progress = playlist_auto_ ? av::sim::playlist_countdown_progress(seconds) : 1.0;

    auto* result_el = document_->GetElementById("playlist-result");
    if (result_el) result_el->SetClass("hidden", playlist_card_hidden_ || menus_.replay_open_);
    if (!playlist_card_hidden_ && !menus_.replay_open_) {
        auto* arc_el = document_->GetElementById("pl-arc-fill");
        auto* num_el = document_->GetElementById("pl-ring-num");
        const std::string ring_text = playlist_auto_ ? std::to_string(remaining) : std::string("Go");
        if (arc_el && num_el) {
            arc_el->SetAttribute("progress", std::format("{:.6f}", progress));
            num_el->SetInnerRML(ring_text);
        } else {
            const auto& current = playlist_queue_[playlist_index_];
            const auto& row = playlist_scores_[playlist_index_];
            const bool cur_timed = row.timed;
            const auto& cur_name = row.name.empty() ? current.code : row.name;
            const auto score = row.scores.back();
            const std::string score_text = score
                ? (cur_timed ? std::format("{:.2f}s", *score) : format_score(*score, false))
                : std::string("-");

            std::string pb_html;
            if (score && (menus_.result_.saved_run || Menus::lobby_capture_view() == "playlist-result")) {
                if (!playlist_prior_best_) {
                    pb_html = "<div class='pl-card-pb'>first score</div>";
                } else if (cur_timed ? (*score < *playlist_prior_best_) : (*score > *playlist_prior_best_)) {
                    const double delta = cur_timed ? (*playlist_prior_best_ - *score) : (*score - *playlist_prior_best_);
                    const std::string delta_str = cur_timed
                        ? std::format("-{:.2f}s", delta)
                        : std::format("+{}", format_score(delta, false));
                    pb_html = std::format("<div class='pl-card-pb'>new best {}</div>", delta_str);
                }
            }

            std::string segs_html;
            for (std::size_t i = 0; i < playlist_queue_.size(); ++i) {
                if (i < playlist_index_) {
                    segs_html += "<div class='pl-seg pl-seg-done'></div>";
                } else if (i == playlist_index_) {
                    const double frac = std::clamp(
                        static_cast<double>(playlist_round_ + 1) / std::max(1, playlist_queue_[i].rounds),
                        0.0, 1.0);
                    segs_html += std::format(
                        "<div class='pl-seg pl-seg-cur'><div class='pl-seg-fill' style='width: {:.1f}%;'></div></div>",
                        frac * 100.0);
                } else {
                    segs_html += "<div class='pl-seg'></div>";
                }
            }

            const bool again = playlist_round_ + 1 < current.rounds;
            const bool done = !again && playlist_index_ + 1 >= playlist_queue_.size();
            const auto& next = again ? current : done ? current : playlist_queue_[playlist_index_ + 1];
            const auto next_it = lobby_by_code_.find(next.code);
            const std::string next_name = done ? std::string("Results")
                : (next_it == lobby_by_code_.end() ? next.code : next_it->second.name);
            const std::string left_meta = current.rounds > 1
                ? std::format("<div class='pl-card-meta'>Round {} of {}</div>",
                              playlist_round_ + 1, current.rounds)
                : std::string{};

            std::string right_html;
            if (done) {
                right_html = "<h2 class='pl-card-title'>Results</h2>";
            } else {
                const std::string next_meta = again
                    ? std::format("Again, round {} of {}", playlist_round_ + 2, current.rounds)
                    : std::format("Next, {} of {}", playlist_index_ + 2, playlist_queue_.size());
                const std::string next_thumb = next_it != lobby_by_code_.end()
                    ? playlist_art(next_it->second)
                    : std::string{};
                const std::string thumb_html = next_thumb.empty()
                    ? "<div class='pl-card-th-box'></div>"
                    : std::format("<div class='pl-card-th-box'><menu-clip class='pl-card-th' still='{}' aria-hidden='true'/></div>", next_thumb);
                right_html = std::format(
                    "<h2 class='pl-card-title'>{}</h2>{}<div class='pl-card-meta'>{}</div>",
                    markup(next_name), thumb_html, next_meta);
            }

            set_text(document_, "playlist-result", std::format(
                "<div class='pl-card es-panel es-line es-text'>"
                "<button action='pl-hide' class='pl-card-hide'><span>\u00d7</span></button>"
                "<div class='pl-card-seg'>{}</div>"
                "<div class='pl-card-in'>"
                "<div class='pl-card-left'><h2 class='pl-card-title'>{}</h2>"
                "<div class='pl-card-sc'>{}</div>{}{}</div>"
                "<div class='playlist-ring-wrap'>"
                "<playlistarc class='playlist-arc es-playlist-track' progress='1.0'></playlistarc>"
                "<playlistarc id='pl-arc-fill' class='playlist-arc es-red' progress='{:.6f}'></playlistarc>"
                "<button action='pl-next' class='playlist-ring'><span id='pl-ring-num'>{}</span></button>"
                "</div>"
                "<div class='pl-card-nx'>{}</div>"
                "</div>"
                "<div class='pl-card-ft'>"
                "<button action='pl-next' class='pl-card-ft-btn'><span class='pl-kbd'>Space</span><span>go now</span></button>"
                "<button action='retry' class='pl-card-ft-btn'><span class='pl-kbd'>R</span><span>retry</span></button>"
                "<button action='pl-stop' class='pl-card-ft-btn'><span class='pl-kbd'>Esc</span><span>stop playlist</span></button>"
                "</div>"
                "</div>",
                segs_html, markup(cur_name), score_text, pb_html, left_meta,
                progress, ring_text, right_html));
        }
        if (result_el) result_el->SetClass("hidden", false);
    }
    if (!playlist_card_hidden_ && playlist_auto_ && remaining == 0 && !menus_.replay_open_) advance_playlist();
}

} // namespace aimval
