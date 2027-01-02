#include "player_screens.hpp"
#include "equipment_icons.hpp"
#include "player_settings.hpp"

#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/sim/lobby_data.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/Geometry.h>
#include <RmlUi/Core/RenderManager.h>
#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/SystemInterface.h>

#include <algorithm>
#include <utility>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <format>
#include <map>
#include <numbers>
#include <ranges>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <vector>
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>

namespace aimval {
namespace {

// Windows exposes the prefers-reduced-motion equivalent. A capture or test can
// force motion off with AIMVAL_REDUCED_MOTION=1; =0 forces it back on.
bool lobby_animations_enabled()
{
    static const bool enabled = [] {
        if (const char* value = std::getenv("AIMVAL_REDUCED_MOTION"); value && *value) {
            return std::string_view(value) == "0";
        }
        BOOL allowed = TRUE;
        if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &allowed, 0)) {
            return allowed != FALSE;
        }
        return true;
    }();
    return enabled;
}

namespace fs = std::filesystem;

fs::path pick_practice_lineup_file(HWND owner, bool sharing)
{
    wchar_t file[MAX_PATH]{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = L"AIMVAL lineup\0*.json\0";
    dialog.lpstrFile = file;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrDefExt = L"json";
    dialog.Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
        (sharing ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    return (sharing ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog)) ? fs::path(file) : fs::path{};
}

class PlaylistArc : public Rml::Element {
public:
    explicit PlaylistArc(const Rml::String& tag) : Element(tag) {}

    void OnRender() override
    {
        const float progress = std::clamp(GetAttribute<float>("progress", 1.0f), 0.0f, 1.0f);
        if (progress == 0.0f) return;
        const float size = std::min(GetClientWidth(), GetClientHeight());
        const float outer = size * 31.0f / 64.0f;
        const float inner = size * 27.0f / 64.0f;
        const auto color = GetComputedValues().color().ToPremultiplied();
        const int segments = std::max(1, static_cast<int>(std::ceil(96.0f * progress)));
        Rml::Mesh mesh;
        for (int i = 0; i <= segments; ++i) {
            const float fraction = 1.0f - progress + progress * i / segments;
            const float angle = 2.0f * std::numbers::pi_v<float> * fraction - std::numbers::pi_v<float> / 2.0f;
            const float x = std::cos(angle), y = std::sin(angle);
            mesh.vertices.push_back({{size / 2 + x * outer, size / 2 + y * outer}, color, {}});
            mesh.vertices.push_back({{size / 2 + x * inner, size / 2 + y * inner}, color, {}});
            if (i < segments) {
                const int n = i * 2;
                mesh.indices.insert(mesh.indices.end(), {n, n + 1, n + 2, n + 2, n + 1, n + 3});
            }
        }
        auto geometry = GetRenderManager()->MakeGeometry(std::move(mesh));
        geometry.Render(GetAbsoluteOffset());
    }
};

// The picker scene used to be two <img> layers, so the opaque overlay covered
// the side and stage on its first frame. RmlUi has no clip-path in this build,
// so the scene quad carries the picker's diagonal itself: everything right of
// the red edge is painted and the lobby stays visible to its left, and the wipe
// reverses along the same line when the picker closes.
class SlantScene : public Rml::Element {
public:
    explicit SlantScene(const Rml::String& tag) : Element(tag) {}

    void OnRender() override
    {
        const float wipe = std::clamp(GetAttribute("wipe", 0.0f), 0.0f, 1.0f);
        const float width = GetClientWidth();
        const float height = GetClientHeight();
        if (wipe <= 0.0f || width < 2.0f || height < 2.0f) return;

        const auto line = lobby_motion::reveal_line(wipe, width);
        const float top = static_cast<float>(line.top);
        const float bottom = static_cast<float>(line.bottom);
        if (bottom >= width) return;

        // Same cover crop as the old `.ml-scene-img` element.
        constexpr float art_w = 1660.0f, art_h = 1020.0f, fan_w = 260.0f;
        const float scale = std::max((width - fan_w) / art_w, height / art_h);
        const float img_w = art_w * std::max(0.01f, scale);
        const float img_h = art_h * std::max(0.01f, scale);

        // Shade under the artwork matches es-bg, so a late or missing texture
        // still reads as the picker instead of the old stage showing through.
        Rml::Mesh cover;
        const Rml::ColourbPremultiplied shade{9, 11, 15, 255};
        AddQuad(cover,
            {std::clamp(top, 0.0f, width), 0.0f, 0.0f, 0.0f},
            {width, 0.0f, 0.0f, 0.0f},
            {width, height, 0.0f, 0.0f},
            {std::clamp(bottom, 0.0f, width), height, 0.0f, 0.0f},
            shade);
        GetRenderManager()->MakeGeometry(std::move(cover)).Render(GetAbsoluteOffset());

        DrawLayer("base", 1.0f, top, bottom, width, height, img_w, img_h, fan_w);
        const float fade = std::clamp(GetAttribute("fade", 0.0f), 0.0f, 1.0f);
        if (fade > 0.0f)
            DrawLayer("next", fade, top, bottom, width, height, img_w, img_h, fan_w);
    }

private:
    struct Corner {
        float x{};
        float y{};
        float u{};
        float v{};
    };

    static void AddQuad(Rml::Mesh& mesh, Corner a, Corner b, Corner c, Corner d,
                        Rml::ColourbPremultiplied colour)
    {
        const int base = static_cast<int>(mesh.vertices.size());
        for (const Corner& p : {a, b, c, d})
            mesh.vertices.push_back({{p.x, p.y}, colour, {p.u, p.v}});
        mesh.indices.insert(mesh.indices.end(),
            {base, base + 1, base + 2, base, base + 2, base + 3});
    }

    void DrawLayer(const char* attribute, float alpha, float top, float bottom,
                   float width, float height, float img_w, float img_h, float img_x)
    {
        const Rml::String src = GetAttribute<Rml::String>(attribute, "");
        if (src.empty()) return;
        const float left = std::clamp(img_x, 0.0f, width);
        if (img_w <= left) return;
        Rml::Texture texture = GetRenderManager()->LoadTexture(src);
        if (!texture) return;
        const auto channel = static_cast<Rml::byte>(
            std::lround(std::clamp(alpha, 0.0f, 1.0f) * 255.0f));
        const Rml::ColourbPremultiplied tint{channel, channel, channel, channel};
        const float x_top = std::max(top, left);
        const float x_bottom = std::max(bottom, left);
        Rml::Mesh mesh;
        AddQuad(mesh,
            {x_top, 0.0f, (x_top - left) / img_w, 0.0f},
            {width, 0.0f, (width - left) / img_w, 0.0f},
            {width, height, (width - left) / img_w, height / img_h},
            {x_bottom, height, (x_bottom - left) / img_w, height / img_h},
            tint);
        GetRenderManager()->MakeGeometry(std::move(mesh)).Render(GetAbsoluteOffset(), texture);
    }
};

std::string html_escape(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        switch (ch) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out.push_back(ch); break;
        }
    }
    return out;
}

std::string format_count_word(int n, std::string_view singular, std::string_view plural)
{
    return std::format("{} {}", n, n == 1 ? singular : plural);
}

std::string format_round_len(int seconds)
{
    if (seconds >= 120 && seconds % 60 == 0) {
        return std::format("{} min", seconds / 60);
    }
    return std::format("{} sec", seconds);
}

} // namespace

fs::path PlayerScreens::lobby_data_dir() const
{
    if (const auto* override_dir = _wgetenv(L"AIMVAL_LOBBY_DATA"); override_dir && *override_dir) {
        return fs::path(override_dir);
    }
    if (!menus_.settings().profile_directory.empty()) {
        return menus_.settings().profile_directory;
    }
    if (const auto* appdata = _wgetenv(L"APPDATA"); appdata && *appdata) {
        return fs::path(appdata) / "AimVal";
    }
    return fs::temp_directory_path() / "AimVal";
}

std::string PlayerScreens::format_score(double value, bool time_based)
{
    if (time_based) {
        return std::format("{:.1f}s", value);
    }
    const auto rounded = static_cast<long long>(std::llround(value));
    const std::string digits = std::to_string(std::abs(rounded));
    std::string out;
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) {
            out.push_back(',');
        }
        out.push_back(digits[i]);
    }
    if (rounded < 0) {
        out.insert(out.begin(), '-');
    }
    return out;
}

const av::sim::DrillFile* PlayerScreens::cached_lobby_drill(const av::sim::LobbyDrillEntry& entry)
{
    if (const auto it = lobby_scene_cache_.find(entry.code); it != lobby_scene_cache_.end()) {
        return &it->second;
    }
    const auto& data_root = data_;
    try {
        av::sim::DrillFile loaded;
        if (entry.code == "aimval-arena") {
            loaded.item.shareCode = entry.code;
            loaded.item.name = entry.fullName;
            loaded.doc = av::sim::parse_scene_doc(av::read_json(data_root / "drills/arena.json"), entry.file);
        } else if (entry.isCreator) {
            const auto path = creator_folder() / entry.file;
            if (!fs::is_regular_file(path)) {
                return nullptr;
            }
            loaded = av::sim::load_drill(path);
        } else {
            loaded = av::sim::load_shipped_drill(data_root, entry.file);
        }
        const auto [it, _] = lobby_scene_cache_.emplace(entry.code, std::move(loaded));
        return &it->second;
    } catch (const std::exception&) {
        return nullptr;
    }
}

namespace {

struct TrackOptionSpec {
    std::string_view key;
    std::string_view label;
    std::vector<std::pair<std::string_view, std::string_view>> choices;
    std::string_view def;
};

const std::array<TrackOptionSpec, 4> kTrackSpecs{{
    {"trSpeed", "Bot speed", {{"slow", "Slow"}, {"normal", "Normal"}, {"fast", "Fast"}}, "normal"},
    {"trDist", "Distance", {{"near", "Close"}, {"normal", "Normal"}, {"far", "Far"}}, "normal"},
    {"trMove", "Movement", {{"smooth", "Smooth"}, {"normal", "Normal"}, {"erratic", "Erratic"}}, "normal"},
    {"trBots", "Bots", {{"1", "1"}, {"2", "2"}, {"3", "3"}, {"4", "4"}, {"5", "5"}}, "1"},
}};

struct GunGroup {
    std::string_view heading;
    std::vector<std::string_view> weapons;
};

constexpr std::array<std::pair<std::string_view, std::string_view>, 3> kSorts{{
    {"rec", "Recommended"},
    {"pop", "Most popular"},
    {"az", "A to Z"},
}};

constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kOnly{{
    {"fav", "Favorites"},
    {"new", "Not played"},
}};

void toggle_hidden(Rml::Element* el, bool hidden)
{
    if (el) {
        el->SetClass("hidden", hidden);
    }
}

std::string build_runs_summary_sub(std::size_t shown, double hours_sec,
                                   const av::sim::LobbyDrillEntry& entry)
{
    std::string sub;
    if (shown == 0) {
        sub = entry.timeBased && entry.lastRunId > 0 ? "No clears yet" : "No runs yet";
    } else if (shown == 1) {
        sub = entry.timeBased ? "1 clear" : "1 run";
    } else {
        sub = std::format("Last {} {}", shown, entry.timeBased ? "clears" : "runs");
    }
    if (hours_sec >= 60.0) {
        sub += std::format(", {} played", av::sim::format_hours_played(hours_sec));
    }
    return sub;
}

} // namespace

void PlayerScreens::lobby_load_state()
{
    const fs::path dir = lobby_data_dir();
    if (!lobby_state_loaded_) {
        lobby_state_loaded_ = true;
        lobby_picks_ = av::sim::load_lobby_picks(dir / "lobby-picks.json");
        lobby_tweaks_ = av::sim::load_drill_tweaks(dir / "drill-tweaks.json");
        lobby_aim_rush_ = av::sim::load_aim_rush_picks(dir / "aim-rush.json");
        lobby_loadouts_ = av::sim::load_drill_loadouts(dir / "start-weapons.json");
        lobby_ranks_ = av::sim::load_enemy_ranks(dir / "enemy-ranks.json");
        playlists_ = av::sim::load_playlists(dir / "es-playlists-v1.json");
        try {
            playlist_runs_ = av::sim::playlist_history(av::read_json(dir / "es-playlist-runs-v1.json"));
        } catch (const std::exception&) {}
        lobby_playlists_.enabled = true;
        lobby_playlists_.count = static_cast<int>(playlists_.size());
        try { playlist_selected_ = av::read_json(dir / "es-playlist-sel-v1.json").get<std::string>(); }
        catch (const std::exception&) {}
        const auto cap = Menus::lobby_capture_view();
        static bool first_load = true;
        const bool launch_picker = !home_active_ && av::sim::lobby_launch_picker(first_load, cap);
        first_load = false;
        if (launch_picker) {
            lobby_picks_.map.clear();
            lobby_picks_.type.clear();
            lobby_picks_.only.clear();
            lobby_menu_ = "map";
            av::sim::save_lobby_picks(dir / "lobby-picks.json", lobby_picks_);
        } else if (cap == "lobby-picker") {
            lobby_menu_ = "map";
        } else if (cap == "lobby-stats") {
            lobby_stats_open_ = true;
        } else if (cap == "lobby-home" || cap == "lobby-minimized" || cap == "lobby-weapon") {
            lobby_picks_ = {};
            lobby_duels_open_ = cap == "lobby-home";
            if (cap == "lobby-weapon") lobby_menu_ = "gun";
        } else if (cap.starts_with("lobby-board")) {
            lobby_picks_ = {};
            lobby_duels_open_ = false;
            lobby_board_full_ = cap == "lobby-board-full";
            workshop_session_ = av::workshop::WorkshopSession{"offline-fixture", "Capture player", "", "fixture-player"};
            const auto row = [](int rank, const char* name, int score, double seconds, double accuracy, bool run) {
                return nlohmann::json{{"rank", rank}, {"name", name}, {"score", score}, {"seconds", seconds}, {"accuracy", accuracy},
                    {"killed", 40}, {"total", 40}, {"createdUtc", "2026-12-20T00:00:00Z"}, {"run", run}};
            };
            nlohmann::json top = nlohmann::json::array();
            for (int i = 1; i <= 24; ++i)
                top.push_back(row(i, i == 2 ? "APlayerNameThatIsAsLongAsDiscordAllows" : "Player", 128450 - i * 1310, 41.3 + i * 1.7, 0.96 - i * 0.011, i < 4));
            const nlohmann::json board{{"playerCount", 34}, {"top", std::move(top)}, {"best", row(31, "Capture player", 70250, 95.2, 0.61, false)}};
            for (const auto& drill : menus_.drills_) lobby_boards_[drill.id] = {board, "offline-fixture"};
        } else if (cap == "playlists" || cap == "playlist-edit") {
            lobby_picks_.map = "Playlists";
            playlist_editing_ = cap == "playlist-edit";
        } else if (cap == "updates") {
            document_->SetClass("updates-open", true);
        }
    }

    if (lobby_picker_on_show_) {
        lobby_picker_on_show_ = false;
        lobby_menu_ = "map";
    }

    std::map<std::string, std::string> map_names;
    for (std::size_t i = 0; i < menus_.maps_.size() && i < menus_.map_names_.size(); ++i) {
        if (!menus_.maps_[i].empty() && menus_.maps_[i] != "*") {
            map_names.emplace(menus_.maps_[i], menus_.map_names_[i]);
        }
    }

    // Reload after a round or profile change, never on each search keystroke.
    bool refresh_scores = lobby_update_runs_cache_ || lobby_entries_.size() != menus_.drills_.size();
    if (lobby_update_runs_cache_) {
        lobby_update_runs_cache_ = false;
        playlist_drill_runs_.clear();
        const auto hours_file = dir / "hours-played.json";
        try {
            av::sim::DrillHistory history(menus_.settings_.profile_directory);
            playlist_drill_runs_ = history.all_runs();
            lobby_hours_ = av::sim::load_or_seed_hours_played(hours_file, &history);
        } catch (const std::exception&) {
            lobby_hours_ = av::sim::load_or_seed_hours_played(hours_file, nullptr);
        }
        lobby_drill_runs_ = playlist_drill_runs_;
        av::sim::merge_openvaim_history(lobby_drill_runs_, dir / "openvaim-history.json");
    }

    // Scores depend only on the loaded runs and the ordered drill codes and types.
    lobby_entries_.resize(menus_.drills_.size());
    lobby_by_code_.clear();
    for (std::size_t i = 0; i < menus_.drills_.size(); ++i) {
        const auto& drill = menus_.drills_[i];
        auto& e = lobby_entries_[i];
        if (e.code != drill.id || e.type != drill.type) refresh_scores = true;
        e.code = drill.id;
        e.fullName = drill.name;
        e.name = av::sim::normalize_lobby_title(drill.name);
        e.file = drill.file;
        e.mapId = drill.map.empty() ? std::string("range") : drill.map;
        e.mapLabel = av::sim::lobby_map_label(drill.map, drill.name, drill.id, drill.is_creator, map_names);
        e.mapKey = av::sim::lobby_map_key(e.mapLabel, e.mapId);
        e.type = drill.type;
        e.typeLabel = av::sim::lobby_type_label(drill.type);
        e.weapon = drill.weapon;
        e.playCount = drill.play_count;
        e.sortOrder = drill.sort_order;
        e.description = drill.description;
        e.buyMenu = drill.buy_menu;
        e.duration = drill.duration;
        e.trackNoFire = drill.track_no_fire;
        e.isCreator = drill.is_creator;
        e.fav = std::ranges::find(menus_.settings_.favorites, drill.id) != menus_.settings_.favorites.end();
        if (e.fullName.starts_with("Easy-")) {
            e.difficultyLevel = 1;
            e.difficultyLabel = "Easy";
        } else if (e.fullName.starts_with("Hard-")) {
            e.difficultyLevel = 3;
            e.difficultyLabel = "Hard";
        } else {
            e.difficultyLevel = 0;
            e.difficultyLabel.clear();
        }
    }
    if (refresh_scores) av::sim::apply_lobby_history(lobby_entries_, lobby_drill_runs_);
    for (auto& e : lobby_entries_) {
        if (refresh_scores) {
            const auto best = e.timeBased ? e.bestTime : e.bestScore;
            if (best) e.bestDisplay = format_score(*best, e.timeBased);
        }
        lobby_by_code_.emplace(e.code, e);
    }

    lobby_groups_ = av::sim::build_lobby_groups(lobby_entries_, lobby_picks_.ver);
    if (menus_.lobby_selection_dirty_ && !menus_.drills_.empty()) {
        const std::string& target_code = menus_.selected().id;
        for (const auto& g : lobby_groups_) {
            const bool match = (g.code == target_code) ||
                std::ranges::any_of(g.versions, [&](const auto& v) { return v.code == target_code; });
            if (match) {
                lobby_picks_.sel = g.key;
                lobby_picks_.ver[g.key] = target_code;
                lobby_picks_.map.clear();
                lobby_picks_.type.clear();
                lobby_picks_.only.clear();
                lobby_search_.clear();
                lobby_groups_ = av::sim::build_lobby_groups(lobby_entries_, lobby_picks_.ver);
                break;
            }
        }
        menus_.lobby_selection_dirty_ = false;
    }
}

bool PlayerScreens::handle_playlist_action(const std::string& action, Rml::Element* element)
{
    if (!action.starts_with("pl-")) return false;
    if (action != "pl-delete") playlist_delete_pending_ = false;
    if (action_ == MenuAction::start) return true;
    const auto dir = lobby_data_dir();
    const std::string value = element->GetAttribute<Rml::String>("value", {});
    auto current = std::ranges::find(playlists_, playlist_selected_, &av::sim::Playlist::id);
    auto save = [&] {
        av::sim::save_playlists(dir / "es-playlists-v1.json", playlists_);
        lobby_playlists_.count = static_cast<int>(playlists_.size());
    };
    auto select = [&](const std::string& id) {
        playlist_pending_scroll_.reset();
        playlist_restore_scroll_ = false;
        save_player_json(dir / "es-playlist-sel-v1.json", id);
        playlist_selected_ = id;
        playlist_summary_.reset();
        playlist_history_open_ = false;
        document_->GetElementById("playlist-stage")->SetScrollTop(0);
    };
    if (action == "pl-new") {
        std::mt19937_64 random(std::random_device{}());
        std::string id;
        do { id = std::format("{:016x}", random()); }
        while (std::ranges::find(playlists_, id, &av::sim::Playlist::id) != playlists_.end());
        playlists_.push_back({id, std::format("Playlist {}", playlists_.size() + 1)});
        save();
        select(id);
        playlist_pick_map_.clear();
        playlist_editing_ = playlist_picking_ = true;
        return true;
    }
    if (action == "pl-select") {
        select(value);
        playlist_editing_ = playlist_picking_ = false;
        playlist_delete_pending_ = false;
        return true;
    }
    if (current == playlists_.end()) return true;
    if (action == "pl-history") {
        playlist_pending_scroll_.reset();
        playlist_list_scroll_ = document_->GetElementById("playlist-stage")->GetScrollTop();
        playlist_history_open_ = true;
        playlist_summary_.reset();
        playlist_editing_ = playlist_picking_ = false;
        document_->GetElementById("playlist-stage")->SetScrollTop(0);
    }
    else if (action == "pl-run" && playlist_history_open_) {
        const auto history = playlist_runs_.find(current->id);
        const int index = element->GetAttribute<int>("index", -1);
        if (history != playlist_runs_.end() && index >= 0 && static_cast<std::size_t>(index) < history->second.size()) {
            playlist_pending_scroll_.reset();
            playlist_history_scroll_ = document_->GetElementById("playlist-stage")->GetScrollTop();
            playlist_summary_ = history->second[index];
            document_->GetElementById("playlist-stage")->SetScrollTop(0);
        }
    }
    else if (action == "pl-summary-back") leave_playlist_history();
    else if (action == "pl-edit") playlist_editing_ = !playlist_editing_;
    else if (action == "pl-pick") { playlist_picking_ = true; playlist_pick_map_.clear(); }
    else if (action == "pl-pick-done") { playlist_picking_ = false; playlist_pick_map_.clear(); }
    else if (action == "pl-pick-map") {
        playlist_pick_map_.clear();
        if (!value.empty()) {
            std::set<std::string> maps;
            for (const auto& group : lobby_groups_) {
                if (const auto entry = lobby_by_code_.find(group.code); entry != lobby_by_code_.end()) maps.insert(entry->second.mapLabel);
            }
            try {
                const auto index = std::stoull(value);
                if (index < maps.size()) playlist_pick_map_ = *std::next(maps.begin(), index);
            } catch (const std::exception&) {}
        }
    }
    else if (action == "pl-auto") { current->autoNext = !current->autoNext; save(); }
    else if (action == "pl-shuffle") { current->shuffle = !current->shuffle; save(); }
    else if (action == "pl-share") Rml::GetSystemInterface()->SetClipboardText(av::sim::playlist_share_code(*current));
    else if (action == "pl-start") {
        std::mt19937 random(std::random_device{}());
        auto queue = av::sim::playlist_queue(*current, random);
        std::erase_if(queue, [&](const auto& item) { return !lobby_by_code_.contains(item.code); });
        if (queue.empty()) {
            menus_.error("Add an available drill before starting this playlist.");
            return true;
        }
        // Do not discard a paused run if a different list has no playable rows.
        playlist_queue_ = std::move(queue);
        playlist_scores_.clear();
        for (const auto& item : playlist_queue_) {
            const auto& entry = lobby_by_code_.at(item.code);
            playlist_scores_.push_back({item.code, entry.name, entry.timeBased, item.rounds, false, {}});
        }
        playlist_index_ = 0;
        playlist_round_ = 0;
        playlist_auto_ = current->autoNext;
        playlist_run_id_ = current->id;
        playlist_run_name_ = current->name;
        playlist_running_ = true;
        playlist_paused_ = false;
        playlist_history_open_ = playlist_editing_ = playlist_picking_ = false;
        playlist_summary_.reset();
        playlist_started_ = std::chrono::steady_clock::now();
        launch_playlist_round();
    }
    else if (action == "pl-resume" && playlist_running_ && playlist_paused_) {
        playlist_paused_ = false;
        launch_playlist_round();
    }
    else if (action == "pl-skip" && playlist_running_ && playlist_paused_) {
        playlist_paused_ = false;
        playlist_scores_[playlist_index_].skipped = true;
        playlist_round_ = playlist_queue_[playlist_index_].rounds - 1;
        advance_playlist();
    }
    else if (action == "pl-cancel" && playlist_paused_) {
        playlist_running_ = playlist_paused_ = false;
    }
    else if (action == "pl-finish" && playlist_running_ && playlist_paused_) {
        playlist_paused_ = false;
        playlist_index_ = playlist_queue_.size() - 1;
        playlist_round_ = playlist_queue_.back().rounds - 1;
        advance_playlist();
    }
    else if (action == "pl-delete") {
        if (!playlist_delete_pending_) { playlist_delete_pending_ = true; return true; }
        playlist_delete_pending_ = false;
        playlists_.erase(current);
        save();
        select(playlists_.empty() ? std::string{} : playlists_.front().id);
    } else if (action == "pl-add") {
        const auto it = std::ranges::find(current->items, value, &av::sim::PlaylistItem::code);
        if (it == current->items.end()) current->items.push_back({value, 1});
        else std::erase_if(current->items, [&](const auto& item) { return item.code == value; });
        save();
    } else if (action == "pl-len" || action == "pl-rank" || action == "pl-play" || action == "pl-copy" ||
               action == "pl-less" || action == "pl-more" || action == "pl-remove" ||
               action == "pl-up" || action == "pl-down") {
        std::size_t index;
        try { index = std::stoull(value); } catch (const std::exception&) { return true; }
        if (index >= current->items.size()) return true;
        auto& item = current->items[index];
        if (action == "pl-play") {
            if ((!playlist_running_ || playlist_paused_) && sync_lobby_launch_config(&item))
                action_ = MenuAction::start;
            return true;
        }
        if (action == "pl-rank") {
            // As in openVaim 1.5.1, rank belongs to the drill, duration to the row.
            const auto rank = element->GetAttribute<Rml::String>("pick", {});
            if (av::sim::is_lobby_rank(rank)) {
                lobby_ranks_[item.code] = rank;
                av::sim::save_enemy_ranks(dir / "enemy-ranks.json", lobby_ranks_);
            }
            return true;
        }
        if (action == "pl-copy") {
            // Snapshot before insertion, which can reallocate the item vector.
            const auto copy = item;
            current->items.insert(current->items.begin() + index + 1, copy);
        }
        else if (action == "pl-len") item.secs = element->GetAttribute<int>("pick", 0);
        else if (action == "pl-remove") current->items.erase(current->items.begin() + index);
        else if (action == "pl-less") current->items[index].rounds = std::max(1, current->items[index].rounds - 1);
        else if (action == "pl-more") current->items[index].rounds = std::min(9, current->items[index].rounds + 1);
        else if (action == "pl-up" && index > 0) std::swap(current->items[index], current->items[index - 1]);
        else if (action == "pl-down" && index + 1 < current->items.size()) std::swap(current->items[index], current->items[index + 1]);
        save();
    }
    return true;
}

void PlayerScreens::ensure_playlist_elements_registered()
{
    static bool registered = [] {
        static Rml::ElementInstancerGeneric<PlaylistArc> arc_instancer;
        static Rml::ElementInstancerGeneric<SlantScene> scene_instancer;
        Rml::Factory::RegisterElementInstancer("playlistarc", &arc_instancer);
        Rml::Factory::RegisterElementInstancer("slantscene", &scene_instancer);
        return true;
    }();
    (void)registered;
}

std::string PlayerScreens::playlist_drill_thumb(const av::sim::LobbyDrillEntry& entry)
{
    const av::sim::DrillFile* loaded = cached_lobby_drill(entry);
    if (!loaded) return {};
    av::sim::DrillFile tweaked_file = *loaded;
    av::sim::DrillTweaks tweaks;
    av::sim::AimRushPick rush;
    if (const auto tit = lobby_tweaks_.find(entry.code); tit != lobby_tweaks_.end()) tweaks = tit->second;
    if (const auto ait = lobby_aim_rush_.find(entry.code); ait != lobby_aim_rush_.end()) rush = ait->second;
    if (av::sim::is_aim_rush_card(entry.code)) av::sim::apply_aim_rush_picks(tweaked_file, rush);
    av::sim::apply_drill_tweaks(tweaked_file, tweaks);
    const av::sim::DrillPlan plan = av::sim::build_drill_plan(tweaked_file.doc);
    const std::string suffix = std::format("{}_t{}_{}_r{}_{}",
        entry.code, tweaks.seconds, tweaks.heads ? 1 : 0, rush.bots, rush.mirror ? 1 : 0);
    return ensure_drill_plan_png(lobby_cache_dir(), data_, plan, suffix, false, *theme_);
}

std::string PlayerScreens::playlist_art(const av::sim::LobbyDrillEntry& entry)
{
    if (const auto photo = cover(entry.mapId); !photo.empty()) return photo;
    const auto plan = playlist_drill_thumb(entry);
    return plan.empty() ? plan : "/" + plan;
}

bool PlayerScreens::handle_playlist_input(Rml::Element* element, bool commit)
{
    if (element->GetId() == "playlist-import") {
        if (!commit || !playlist_picking_) return true;
        const auto* input = dynamic_cast<Rml::ElementFormControl*>(element);
        const auto current = std::ranges::find(playlists_, playlist_selected_, &av::sim::Playlist::id);
        const auto decoded = input ? av::sim::decode_playlist_share_code(input->GetValue()) : std::nullopt;
        if (current != playlists_.end() && current->items.empty() && decoded && !decoded->items.empty()) {
            current->items = decoded->items;
            if (current->name.starts_with("Playlist ")) current->name = decoded->name;
            av::sim::save_playlists(lobby_data_dir() / "es-playlists-v1.json", playlists_);
            playlist_editing_ = playlist_picking_ = false;
            menus_.error({});
        } else menus_.error("Invalid playlist code");
        update_ = true;
        return true;
    }
    if (element->GetId() != "playlist-name") return false;
    if (!commit || !playlist_editing_) return true;
    const auto current = std::ranges::find(playlists_, playlist_selected_, &av::sim::Playlist::id);
    const auto* input = dynamic_cast<Rml::ElementFormControl*>(element);
    if (current != playlists_.end() && input && !input->GetValue().empty() &&
        current->name != input->GetValue()) {
        current->name = input->GetValue();
        av::sim::save_playlists(lobby_data_dir() / "es-playlists-v1.json", playlists_);
    }
    update_ = true;
    return true;
}

void PlayerScreens::handle_playlist_drag(Rml::Event& event)
{
    if (event.GetId() == Rml::EventId::Dragstart) {
        playlist_drag_index_ = -1;
        for (auto* el = event.GetTargetElement(); el; el = el->GetParentNode()) {
            if (el->HasAttribute("data-pl-index")) {
                playlist_drag_index_ = el->GetAttribute<int>("data-pl-index", -1);
                break;
            }
        }
        return;
    }
    if (event.GetId() != Rml::EventId::Dragend || playlist_drag_index_ < 0) return;
    int target = -1;
    for (auto* el = ui_.context().GetHoverElement(); el; el = el->GetParentNode()) {
        if (el->HasAttribute("data-pl-index")) { target = el->GetAttribute<int>("data-pl-index", -1); break; }
    }
    const auto current = std::ranges::find(playlists_, playlist_selected_, &av::sim::Playlist::id);
    if (current != playlists_.end() && target >= 0 &&
        static_cast<std::size_t>(target) < current->items.size() &&
        static_cast<std::size_t>(playlist_drag_index_) < current->items.size()) {
        auto item = current->items[playlist_drag_index_];
        current->items.erase(current->items.begin() + playlist_drag_index_);
        current->items.insert(current->items.begin() + target, std::move(item));
        av::sim::save_playlists(lobby_data_dir() / "es-playlists-v1.json", playlists_);
        update_ = true;
    }
    playlist_drag_index_ = -1;
}

// Shipped drills and downloaded Workshop drills have a board. Drafts, the arena and playlists have none.
static bool has_leaderboard(const av::sim::LobbyDrillEntry& entry)
{
    return entry.code.size() == 16 && entry.code.find_first_not_of("0123456789abcdef") == std::string::npos &&
        (!entry.isCreator || entry.file == "workshop-" + entry.code + ".json");
}

bool PlayerScreens::sync_lobby_launch_config(const av::sim::PlaylistItem* row)
{
    DrillLaunchConfig cfg;
    lobby_board_note_.clear();
    // A saved playlist version wins over the lobby's last-opened Easy/Hard selection.
    std::string code;
    if (row) {
        code = row->code;
    } else {
        const auto group = std::ranges::find(lobby_groups_, lobby_picks_.sel, &av::sim::LobbyDrillGroup::key);
        if (group != lobby_groups_.end()) code = group->code;
        else if (!menus_.drills_.empty()) code = menus_.selected().id;
    }
    const auto drill = std::ranges::find(menus_.drills_, code, &Drill::id);
    if (row && (drill == menus_.drills_.end() || !lobby_by_code_.contains(code))) {
        menus_.error("Playlist drill is no longer available. Skip it or choose another drill.");
        return false;
    }
    if (drill != menus_.drills_.end()) menus_.selected_ = static_cast<std::size_t>(drill - menus_.drills_.begin());

    const auto entry_it = lobby_by_code_.find(code);
    if (entry_it != lobby_by_code_.end()) {
        const auto& entry = entry_it->second;
        const auto* df = cached_lobby_drill(entry);
        if (entry.buyMenu) {
            const auto l_it = lobby_loadouts_.find(code);
            const auto pick = l_it != lobby_loadouts_.end() ? l_it->second : av::sim::DrillLoadoutPick{};
            const auto guns = av::sim::resolve_start_guns(entry.weapon, pick);
            cfg.start_weapon = guns.first;
            cfg.secondary_weapon = guns.side;
            if (guns.main) cfg.primary_weapon = *guns.main;
        }
        if (const auto t_it = lobby_tweaks_.find(code); t_it != lobby_tweaks_.end()) {
            const auto tweaks = av::sim::clean_drill_tweaks(t_it->second);
            if (tweaks != av::sim::DrillTweaks{}) cfg.tweaks = tweaks;
        }
        if (av::sim::is_aim_rush_card(code)) {
            const auto a_it = lobby_aim_rush_.find(code);
            const auto rush = a_it != lobby_aim_rush_.end() ? av::sim::clean_aim_rush_pick(a_it->second) : av::sim::AimRushPick{};
            if (rush != av::sim::AimRushPick{}) cfg.aim_rush = rush;
        }
        if (df) {
            if (row) cfg.tweaks = av::sim::playlist_tweaks(cfg.tweaks, df->doc.rules.duration, row->secs);
            const auto r_it = lobby_ranks_.find(code);
            const std::string picked = r_it != lobby_ranks_.end() ? r_it->second : std::string{};
            const auto info = av::sim::drill_rank_info(df->doc, entry.type, entry.fullName, picked);
            if (!info.rank.empty()) {
                cfg.rank_id = info.rank;
                if (!row) {
                    const auto rank = std::ranges::find(rank_ids, info.rank);
                    if (rank != rank_ids.end()) menus_.settings_.rank = static_cast<int>(rank - rank_ids.begin());
                }
            }
            if (!row && has_leaderboard(entry)) {
                if (workshop_run_ && workshop_run_->code != code) workshop_run_.reset();
                if (info.rank != info.made) {
                    lobby_board_note_ = std::format("Set the enemy rank back to {} to count for the leaderboard.",
                        av::sim::lobby_rank_name(info.made));
                } else if (cfg.tweaks || cfg.aim_rush) {
                    lobby_board_note_ = "Changed drill settings don't count for the leaderboard.";
                } else if (workshop_session_ && !workshop_session_->token.empty() && workshop_session_->account_id) {
                    WorkshopOrigin origin{*df, code, *workshop_session_->account_id};
                    origin.builtin = !entry.isCreator;
                    // A replay starts with the drill's own weapons.
                    const auto l_it = lobby_loadouts_.find(code);
                    const bool own_guns = l_it == lobby_loadouts_.end() || l_it->second == av::sim::DrillLoadoutPick{};
                    const auto board = lobby_boards_.find(code);
                    origin.ranked = own_guns && ((workshop_run_ && workshop_run_->ranked) ||
                        (board != lobby_boards_.end() && board->second.scores.is_object() &&
                         board->second.scores.value("ranked", false)));
                    origin.share_replay = origin.ranked && menus_.settings_.share_ranked_replays;
                    if (!origin.builtin) cfg.rank_id.clear();
                    cfg.workshop = std::move(origin);
                }
            }
        }
    }
    menus_.launch_config_ = std::move(cfg);
    return true;
}

void PlayerScreens::request_lobby_scene(std::string id)
{
    // Only the newest target is kept; rapid hover never grows a queue.
    lobby_scene_queue_.request(std::move(id));
}

void PlayerScreens::pump_lobby_scene(double now)
{
    // At most one background build runs at a time, so hover storms cannot
    // spawn a thread per row and A B A cannot write one cache file twice.
    if (lobby_scene_future_.valid()) {
        if (lobby_scene_future_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        LobbySceneLoad load = lobby_scene_future_.get();
        if (!lobby_scene_queue_.finish(load.id)) return;
        if (!lobby_scene_gate_.is_latest(load.request)) {
            // A reset happened after this build started; prepare it again.
            lobby_scene_queue_.discard_result();
            return;
        }
        // A composite that could not be written (missing art or an unwritable
        // cache) must not wipe a flat panel over the lobby. Keep the accepted
        // target so the next picker open retries it instead of looping.
        std::error_code file_error;
        const fs::path written = lobby_cache_dir() / fs::path(load.src).filename();
        if (load.src.empty() || !fs::is_regular_file(written, file_error) ||
            fs::file_size(written, file_error) <= 8) {
            return;
        }
        show_lobby_scene(load.id, load.src, now);
        return;
    }

    // Returning to the scene already on screen cancels a blend toward another
    // row and needs no build.
    const std::string& target = lobby_scene_queue_.wanted_id();
    if (!target.empty() && target == lobby_scene_shown_) {
        if (!lobby_scene_next_id_.empty()) {
            if (auto* scene = document_->GetElementById("ml-scene")) {
                scene->SetAttribute("next", Rml::String());
                scene->SetAttribute("fade", 0.0f);
            }
            lobby_scene_next_id_.clear();
            lobby_scene_next_src_.clear();
            lobby_scene_fade_.set(now, 0.0);
            lobby_scene_queue_.discard_result();
            update_lobby_caption(lobby_scene_shown_);
        }
        return;
    }

    if (!lobby_scene_queue_.has_work()) return;
    const std::string id = lobby_scene_queue_.next();
    if (id.empty()) return;
    const auto request = lobby_scene_gate_.issue();
    const fs::path cache = lobby_cache_dir();
    const fs::path data_root = data_;
    lobby_scene_future_ = std::async(std::launch::async,
        [id, request, cache, data_root]() -> LobbySceneLoad {
            return LobbySceneLoad{id, ensure_picker_scene_png(cache, data_root, id), request};
        });
}

void PlayerScreens::show_lobby_scene(std::string id, std::string src, double now)
{
    if (src.empty()) return;
    auto* scene = document_->GetElementById("ml-scene");
    if (!scene) return;
    if (lobby_scene_shown_ == id && lobby_scene_next_id_.empty()) return;
    if (id == lobby_scene_next_id_) return;

    if (lobby_scene_shown_.empty()) {
        scene->SetAttribute("base", "/" + src);
        scene->SetAttribute("next", Rml::String());
        scene->SetAttribute("fade", 0.0f);
        lobby_scene_shown_ = id;
    } else {
        // Finish an in-flight blend on the base layer before starting the next one so
        // a rapid sequence never leaves the two layers out of sync.
        if (!lobby_scene_next_id_.empty()) {
            scene->SetAttribute("base", "/" + lobby_scene_next_src_);
            lobby_scene_shown_ = lobby_scene_next_id_;
        }
        lobby_scene_next_id_ = id;
        lobby_scene_next_src_ = src;
        scene->SetAttribute("next", "/" + src);
        scene->SetAttribute("fade", 0.0f);
        lobby_scene_fade_.set(now, 0.0);
        lobby_scene_fade_.retarget(now, 1.0,
            lobby_motion_enabled_ ? lobby_motion::preview_fade : 0.0,
            lobby_motion::linear);
    }

    update_lobby_caption(id);
}

void PlayerScreens::update_lobby_caption(std::string_view id)
{
    const auto items = av::sim::build_lobby_map_picker(
        lobby_groups_, lobby_by_code_, lobby_playlists_.enabled, lobby_playlists_.count);
    for (const auto& item : items) {
        if (item.id != id) continue;
        set_text(document_, "ml-scene-title", markup(item.label));
        set_text(document_, "ml-scene-count",
                 item.isCreate ? std::string("Scenario studio")
                               : format_count_word(item.count, "drill", "drills"));
        break;
    }
}

void PlayerScreens::start_lobby_picker_close()
{
    if (lobby_menu_ != "map" || !lobby_picker_visible_ || lobby_picker_closing_) return;
    lobby_picker_closing_ = true;
    update_ = true;
}

void PlayerScreens::lobby_motion_reset()
{
    const double now = lobby_motion_now_;
    for (auto* timer : {&lobby_caption_, &lobby_scene_fade_, &lobby_stats_fade_,
                        &lobby_stats_panel_, &lobby_chevron_, &lobby_duels_slide_, &lobby_nav_fade_}) {
        timer->set(now, 0.0);
    }
    lobby_intro_.fan.set(now, 0.0);
    lobby_intro_.scene.set(now, 0.0);
    lobby_intro_.scene_started = false;
    for (auto& weight : lobby_band_weights_) weight.set(now, 1.0);
    lobby_band_weights_.clear();
    lobby_band_labels_.clear();
    // Do not destroy a pending build here: its future destructor waits for the
    // background work and would stall the UI thread. Leave it to the pump; the
    // cleared queue and reset gate make its result stale.
    lobby_scene_queue_.reset();
    lobby_scene_gate_.reset();
    lobby_scene_shown_.clear();
    lobby_scene_next_id_.clear();
    lobby_scene_next_src_.clear();
    lobby_committed_scene_id_ = "all";
    lobby_picker_visible_ = false;
    lobby_picker_closing_ = false;
    lobby_nav_fade_pending_ = false;
    lobby_motion_now_ = 0.0;
}

void PlayerScreens::update_lobby_motion(double now)
{
    if (screen_ != Screen::drills || !document_) return;
    lobby_motion_now_ = now;
    lobby_motion_enabled_ = lobby_animations_enabled() &&
                            menus_.settings_.interface_mode != InterfaceMode::performance;

    const bool open = lobby_menu_ == "map" && !lobby_picker_closing_;
    if (lobby_picker_closing_) {
        lobby_picker_closing_ = false;
        lobby_menu_.clear();
        update_ = true;
    }
    lobby_picker_visible_ = open;
    toggle_hidden(document_->GetElementById("ml-picker"), !open);
    document_->SetClass("drills-maps-open", open);
    if (auto* banner = document_->GetElementById("ml-banner")) {
        const auto expanded = open ? "true" : "false";
        if (banner->GetAttribute<Rml::String>("aria-expanded", {}) != expanded) {
            banner->SetAttribute("aria-expanded", expanded);
        }
    }

    const bool drills = lobby_picks_.map != "Playlists";
    const bool show_duels = lobby_duels_open_ && drills && !open;
    if (auto* button = document_->GetElementById("btn-duels-drawer")) {
        button->SetClass("es-red-wash", show_duels);
    }
    lobby_motion::aim(lobby_duels_slide_, now, show_duels ? 1.0 : 0.0,
        lobby_motion_enabled_ && drills ? lobby_motion::duels_slide : 0.0, lobby_motion::panel_ease);
    if (auto* drawer = document_->GetElementById("duels")) {
        const double visible = lobby_duels_slide_.value(now, lobby_motion::panel_ease);
        const bool mounted = show_duels || visible > 0.0;
        toggle_hidden(drawer, !mounted);
        document_->SetClass("drills-duels-open", mounted);
        drawer->SetClass("duels-closing", !show_duels);
        if (lobby_duels_slide_.moving(now)) {
            drawer->SetProperty("opacity", std::format("{:.3f}", visible));
            drawer->SetProperty("transform", std::format("translateX({:.2f}px)", 24.0 * (1.0 - visible)));
        } else {
            drawer->RemoveProperty("opacity");
            drawer->RemoveProperty("transform");
        }
    }

    // Weapon picker chevron, 150 ms.
    lobby_motion::aim(lobby_chevron_, now, lobby_menu_ == "gun" ? 1.0 : 0.0,
        lobby_motion_enabled_ ? lobby_motion::chevron_turn : 0.0,
        lobby_motion::expand_ease);
    if (auto* chev = document_->GetElementById("ml-gun-chev")) {
        chev->SetProperty("transform",
            std::format("rotate({:.1f}deg)",
                180.0 * lobby_chevron_.value(now, lobby_motion::expand_ease)));
    }

    // Stats shade and panel, 150 ms and 200 ms.
    lobby_motion::aim(lobby_stats_fade_, now, lobby_stats_open_ ? 1.0 : 0.0,
        lobby_motion_enabled_ ? lobby_motion::stats_shade : 0.0,
        lobby_motion::panel_ease);
    lobby_motion::aim(lobby_stats_panel_, now, lobby_stats_open_ ? 1.0 : 0.0,
        lobby_motion_enabled_ ? lobby_motion::stats_panel : 0.0,
        lobby_motion::panel_ease);
    const double shade = lobby_stats_fade_.value(now, lobby_motion::panel_ease);
    const double panel = lobby_stats_panel_.value(now, lobby_motion::panel_ease);
    if (auto* scrim = document_->GetElementById("ml-stats-scrim")) {
        scrim->SetProperty("opacity", std::format("{:.3f}", shade));
    }
    if (auto* pan = document_->GetElementById("ml-stats-pan")) {
        pan->SetProperty("transform",
            std::format("translateX({:.1f}px)", 60.0 * (1.0 - panel)));
    }
    if (auto* stats = document_->GetElementById("ml-stats")) {
        if (!lobby_stats_open_ && !lobby_stats_fade_.moving(now) &&
            !lobby_stats_panel_.moving(now) && shade <= 0.001 && panel <= 0.001) {
            toggle_hidden(stats, true);
        }
    }

    // 120 ms linear panel fade when a map, type, sort or selection mounts new rows.
    if (lobby_nav_fade_pending_) {
        lobby_nav_fade_pending_ = false;
        lobby_nav_fade_.set(now, 0.0);
        lobby_nav_fade_.retarget(now, 1.0,
            lobby_motion_enabled_ ? lobby_motion::nav_fade : 0.0,
            lobby_motion::linear);
    }
    if (auto* list = document_->GetElementById("ml-list")) {
        const double fade = lobby_nav_fade_.value(now, lobby_motion::linear);
        list->SetProperty("opacity", std::format("{:.3f}", fade));
        update_drill_cards(list);
    }
}

// Short drill name and its difficulty, for the photo cards.
static std::pair<std::string, std::string> home_drill_title(const av::sim::LobbyDrillEntry& entry)
{
    std::string name = entry.name;
    std::string difficulty;
    for (const std::string_view prefix : {"Easy", "Medium", "Hard"}) {
        if (!name.starts_with(std::string(prefix) + "-")) continue;
        if (const auto split = name.find(" - "); split != name.npos) {
            name.erase(0, split + 3);
            difficulty = prefix;
        }
        break;
    }
    if (const auto suffix = name.find(", pre-aim"); suffix != name.npos) name.erase(suffix, 9);
    if (const auto label = entry.mapLabel + " "; _strnicmp(name.c_str(), label.c_str(), label.size()) == 0) {
        auto start = name.find_first_not_of(" -", entry.mapLabel.size());
        if (start != name.npos && name.substr(start).starts_with("Drill ")) start += 6;
        if (start < name.size()) name.erase(0, start);
    }
    if (!name.empty() && name.front() >= 'a' && name.front() <= 'z') name.front() -= 'a' - 'A';
    return std::pair(std::move(name), std::move(difficulty));
}

std::string PlayerScreens::home_drill_card(const av::sim::LobbyDrillEntry& entry, int width)
{
    const auto [name, difficulty] = home_drill_title(entry);
    const auto thumb = playlist_drill_thumb(entry);
    const bool starred = std::ranges::find(menus_.settings_.favorites, entry.code) != menus_.settings_.favorites.end();
    return std::format(
        "<div class='home-drill' style='width:{}px'><button class='home-drill-hit' action='home-start' value='{}'>"
        "<menu-clip class='home-photo home-shelf-photo' data-map='{}' aria-hidden='true'/><menu-clip class='home-drill-shade' still='/ui/menu/home/drill-shade.png' stretch='' aria-hidden='true'/>{}"
        "<div class='home-drill-copy'><strong>{}</strong><span>{}</span></div></button>"
        "<button class='home-star' action='home-star' value='{}' aria-label='{}' aria-pressed='{}'><img src='/{}'/></button></div>",
        width, markup(entry.code), markup(entry.mapId),
        thumb.empty() ? std::string{} : std::format("<menu-clip class='home-minimap' still='/{}' stretch='' aria-hidden='true'/>", markup(thumb)),
        markup(name), markup(difficulty.empty() ? entry.mapLabel : entry.mapLabel + " \xc2\xb7 " + difficulty),
        markup(entry.code), starred ? "Remove favorite" : "Favorite", starred ? "true" : "false",
        ensure_tool_icon_png(lobby_cache_dir(), starred ? "star-on" : "star"));
}

// Other drills on the same map. Unplayed ones come first, one card per drill.
std::vector<const av::sim::LobbyDrillEntry*> PlayerScreens::same_map_drills(const av::sim::LobbyDrillEntry& current)
{
    std::vector<const av::sim::LobbyDrillEntry*> found;
    if (current.mapId == "range") return found;
    std::set<std::string> played;
    for (const auto& entry : lobby_entries_) {
        if (entry.mapId != current.mapId) continue;
        found.push_back(&entry);
        if (entry.lastRunPosition) played.insert(home_drill_title(entry).first);
    }
    std::ranges::stable_sort(found, [&](const auto* a, const auto* b) {
        const bool a_played = played.contains(home_drill_title(*a).first);
        const bool b_played = played.contains(home_drill_title(*b).first);
        return a_played != b_played ? b_played : a->playCount > b->playCount;
    });
    std::set<std::string> seen{home_drill_title(current).first};
    std::erase_if(found, [&](const auto* entry) { return !seen.insert(home_drill_title(*entry).first).second; });
    return found;
}

void PlayerScreens::update_more_drills()
{
    auto* section = document_->GetElementById("more-drills");
    if (!section) return;
    if (lobby_entries_.empty() || lobby_update_runs_cache_) lobby_load_state();
    const auto current = lobby_by_code_.find(menus_.selected().id);
    std::vector<const av::sim::LobbyDrillEntry*> drills;
    if (!playlist_running() && current != lobby_by_code_.end()) drills = same_map_drills(current->second);
    section->SetClass("is-hidden", drills.empty());
    if (drills.empty()) return;
    const int width = std::max(1, static_cast<int>(home_width_) - 48);
    const int columns = std::max(1, (width + 15) / 250);
    if (static_cast<int>(drills.size()) > columns) drills.resize(columns);
    std::string cards;
    for (const auto* entry : drills) cards += home_drill_card(*entry, (width - (columns - 1) * 15) / columns);
    auto* track = document_->GetElementById("more-drills-track");
    track->SetClass("home-track-full", static_cast<int>(drills.size()) >= columns);
    if (track->GetAttribute<Rml::String>("data-cards", {}) != cards) {
        track->SetAttribute("data-cards", cards);
        track->SetInnerRML(cards);
    }
    Rml::ElementList photos;
    track->QuerySelectorAll(photos, ".home-photo");
    for (auto* photo : photos) update_pause_map_art(*photo, photo->GetAttribute<Rml::String>("data-map", {}));
}

std::string PlayerScreens::likely_drill_map() const
{
    if (home_active_) return home_map_;
    const auto group = std::ranges::find(lobby_groups_, lobby_picks_.sel, &av::sim::LobbyDrillGroup::key);
    if (group == lobby_groups_.end()) return {};
    const auto entry = lobby_by_code_.find(group->code);
    return entry == lobby_by_code_.end() || entry->second.mapId == "range" ? std::string{} : entry->second.mapId;
}

void PlayerScreens::update_home()
{
    using Entry = av::sim::LobbyDrillEntry;
    const auto& title = home_drill_title;
    std::vector<const Entry*> recent;
    for (const auto& entry : lobby_entries_) {
        if (entry.lastRunPosition) recent.push_back(&entry);
    }
    std::ranges::sort(recent, std::greater{}, &Entry::lastRunPosition);
    const auto* last_played = recent.empty() ? nullptr : recent.front();
    if (!home_catalog_.valid() && !home_workshop_loaded_ && !home_workshop_failed_) {
        try {
            home_catalog_ = std::async(std::launch::async, [] {
                return av::workshop::catalog({}, {}, 1, av::workshop::CatalogSort::popular);
            });
        } catch (const std::exception&) { home_workshop_failed_ = true; }
    }
    if (home_catalog_.valid() &&
        home_catalog_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            const auto catalog = home_catalog_.get();
            for (const auto& item : catalog.at("items")) {
                try {
                    const auto code = item.at("shareCode").get<std::string>();
                    (void)av::workshop::download_path(code);
                    auto map = av::workshop::catalog_map_id(item);
                    if (map.empty()) map = "range";
                    if (map != "range" && std::ranges::find(menus_.maps_, map) == menus_.maps_.end()) continue;
                    auto title = item.at("title").get<std::string>();
                    for (auto pos = title.find("\xef\xbf\xbd"); pos != std::string::npos;
                         pos = title.find("\xef\xbf\xbd", pos)) title.erase(pos, 3);
                    home_maps_.push_back({code, std::move(title), map, item.value("ranked", false)});
                } catch (const std::exception&) { continue; }
            }
            home_workshop_loaded_ = true;
        } catch (const std::exception&) { home_workshop_failed_ = true; }
    }
    const int rail = home_width_ >= 1440 ? 415 : home_width_ >= 1040 ? 365 : 0;
    const int shelf_width = std::max(1, static_cast<int>(home_width_) - 48 - rail);
    const int columns = home_columns_ = std::max(1, (shelf_width + 15) / 250);
    const int card_width = (shelf_width - (columns - 1) * 15) / columns;
    const auto shelf = [&](int index, const char* id) {
        auto& first = home_first_card_[index];
        const bool workshop = index == 1;
        const int count = static_cast<int>(workshop ? home_maps_.size() : recent.size());
        const int last = std::max(0, count - columns);
        first = std::clamp(first, 0, last);
        std::string cards;
        for (int i = first; i < std::min(count, first + columns); ++i) {
            if (workshop) {
                const auto& item = home_maps_[i];
                const bool pending = workshop_play_.valid() && workshop_play_code_ == item.code;
                cards += std::format(
                    "<div class='home-drill' style='width:{}px'><button class='home-drill-hit' action='home-workshop-play' code='{}' ranked='{}'>"
                    "<menu-clip class='home-photo home-shelf-photo' data-map='{}' aria-hidden='true'/>"
                    "<menu-clip class='home-drill-shade' still='/ui/menu/home/tile-shade.png' stretch='' aria-hidden='true'/>"
                    "<div class='home-drill-copy'><strong title='{}'>{}</strong><span>{}</span></div></button></div>",
                    card_width, markup(item.code), item.ranked ? 1 : 0, markup(item.map), markup(item.title), markup(item.title),
                    pending ? t("Preparing drill...") : markup(menus_.map_name(item.map)));
            } else {
                cards += home_drill_card(*recent[i], card_width);
            }
        }
        if (cards.empty() && workshop && home_workshop_failed_) {
            cards = "<div class='home-shelf-empty home-tools'><span class='es-text'>" + t("Workshop unavailable.") +
                    "</span><button class='es-control' action='home-workshop-retry'>" + t("Retry") + "</button></div>";
        } else if (cards.empty()) {
            const auto message = !workshop ? "Your recent drills will show up here."
                : home_catalog_.valid() ? "Loading Workshop maps..."
                : "No Workshop maps available.";
            cards = std::format("<p class='home-shelf-empty es-text'>{}</p>", t(message));
        }
        auto* track = document_->GetElementById(id);
        track->SetClass("home-track-full", count >= columns);
        track->SetAttribute("data-last-card", last);
        if (track->GetAttribute<Rml::String>("data-cards", {}) != cards) {
            track->SetAttribute("data-cards", cards);
            track->SetInnerRML(cards);
        }
        Rml::ElementList photos;
        track->QuerySelectorAll(photos, ".home-photo");
        for (auto* photo : photos) {
            update_pause_map_art(*photo, photo->GetAttribute<Rml::String>("data-map", {}));
        }
        for (const int step : {-1, 1}) {
            auto* button = document_->QuerySelector(std::format("[action=home-page][shelf='{}'][step='{}']", index, step));
            const bool disabled = step < 0 ? first == 0 : first == last;
            if (disabled) button->SetAttribute("disabled", "");
            else button->RemoveAttribute("disabled");
        }
    };
    shelf(0, "home-recent");
    shelf(1, "home-workshop");

    const auto* drill = last_played ? last_played : lobby_entries_.empty() ? nullptr : &lobby_entries_.front();
    home_map_ = drill && drill->mapId != "range" ? drill->mapId : std::string{};
    std::string training;
    if (drill) training = std::format("<strong>{}</strong><span class='es-muted'>{}</span>",
                                     markup(title(*drill).first), markup(drill->mapLabel));
    training += "<div class='home-tools'>";
    if (drill) training += std::format("<button class='es-primary' action='home-start' value='{}'>{}</button>",
                                      markup(drill->code), last_played ? t("Play again") : t("Start training"));
    set_text(document_, "home-training-detail", training + "<button class='es-control' action='nav-drills'>Browse drills</button></div>");
    auto playlist = std::ranges::find(playlists_, playlist_selected_, &av::sim::Playlist::id);
    if (playlist == playlists_.end() && !playlists_.empty()) playlist = playlists_.begin();
    std::string playlist_text;
    if (playlist != playlists_.end()) {
        playlist_text = std::format("<strong>{}</strong><span class='es-muted'>{} {}</span>", markup(playlist->name),
            playlist->items.size(), playlist->items.size() == 1 ? t("drill") : t("drills"));
    }
    playlist_text += "<div class='home-tools'>";
    if (playlist != playlists_.end() && !playlist->items.empty())
        playlist_text += std::format("<button class='es-control' action='home-playlist' value='{}'>Start playlist</button>", markup(playlist->id));
    set_text(document_, "home-playlists-detail", playlist_text + "<button class='es-control' action='nav-playlists'>Manage</button></div>");
    update_home_loadout();
}

void PlayerScreens::update_home_standings()
{
    auto* list = document_->GetElementById("home-standings-rows");
    if (!list) return;
    const auto ready = [](const auto& request) {
        return request.valid() && request.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    };
    bool changed = false;
    if (ready(home_standings_request_)) {
        changed = true;
        try {
            auto rows = home_standings_request_.get();
            for (auto& row : rows) {
                const auto previous = std::ranges::find(home_standings_, row.avatar_key, &Menus::HomeStanding::avatar_key);
                if (previous != home_standings_.end()) row.avatar = previous->avatar;
            }
            home_standings_ = std::move(rows);
            home_standings_loaded_ = true;
            if (!home_standings_.empty()) {
                home_avatar_request_ = std::async(std::launch::async, Menus::cache_home_avatars, home_standings_);
            }
        } catch (const std::exception&) {
            home_standings_loaded_ = !home_standings_.empty();
        }
    }
    if (ready(home_avatar_request_)) {
        changed = true;
        try { home_standings_ = home_avatar_request_.get(); }
        catch (const std::exception&) { /* Keep the ranks available. */ }
    }
    const auto now = std::chrono::steady_clock::now();
    if (!home_standings_request_.valid() && !home_avatar_request_.valid() && now >= home_standings_due_) {
        home_standings_due_ = now + std::chrono::minutes(1);
        try { home_standings_request_ = menus_.fetch_home_standings(); }
        catch (const std::exception&) { changed = true; }
    }
    if (!changed && list->HasChildNodes()) return;
    std::string cards;
    const auto fallback = home_standings_.empty() ? std::string{} :
        ensure_account_avatar_png(lobby_cache_dir(), {}, "standings");
    for (std::size_t i = 0; i < home_standings_.size(); ++i) {
        const auto& row = home_standings_[i];
        cards += std::format("<div class='home-standing'><span class='home-standing-rank es-muted'>{}</span>"
                             "<menu-clip class='home-standing-avatar' still='/{}' aria-hidden='true'/>"
                             "<div class='home-standing-copy'><strong title='{}'>{}</strong>"
                             "<span class='es-muted'>{} {}</span></div></div>", i + 1,
                             markup(row.avatar.empty() ? fallback : row.avatar), markup(row.name),
                             markup(row.name), row.wins, t(row.wins == 1 ? "win" : "wins"));
    }
    if (cards.empty()) {
        const auto status = home_standings_loaded_ ? "Top players will show up here." :
            home_standings_request_.valid() ? "Loading standings..." : "Standings unavailable.";
        cards = std::format("<span class='es-muted' role='status'>{}</span>", t(status));
    }
    set_text_if_changed(*list, cards);
}

void PlayerScreens::check_home_empty_shelves()
{
    auto* track = document_->GetElementById("home-recent");
    const auto require_empty = [&](std::string_view message) {
        const auto* empty = track->QuerySelector(".home-shelf-empty");
        if (!empty || empty->GetInnerRML() != t(message)) throw std::runtime_error("Home shelf empty state failed");
    };
    lobby_drill_runs_.clear();
    av::sim::apply_lobby_history(lobby_entries_, lobby_drill_runs_);
    update_home();
    require_empty("Your recent drills will show up here.");
    track = document_->GetElementById("home-workshop");
    home_maps_.clear();
    std::promise<nlohmann::json> fixture;
    home_catalog_ = fixture.get_future();
    update_home();
    require_empty("Loading Workshop maps...");
    fixture.set_value({{"items", {{{"shareCode", "0123456789abcdef"}, {"title", "Practice"}, {"mapId", "ascent"}, {"ranked", true}}}}});
    update_home();
    if (!track->QuerySelector("[action=home-workshop-play][code='0123456789abcdef'][ranked='1']"))
        throw std::runtime_error("Workshop card lost its play action");
    std::fprintf(stderr, "Home empty shelves test passed\n");
}

void PlayerScreens::check_results_pick()
{
    const auto played = menus_.selected().id;
    menus_.select_drill(menus_.selected().file); // Every launch leaves the picked drill marked as new.
    auto* card = document_->QuerySelector("#more-drills-track [action=home-start]");
    if (!card) throw std::runtime_error("Results pick test found no cards");
    const auto value = card->GetAttribute<Rml::String>("value", {});
    handle_home_action("home-start", card);
    if (value == played || action_ != MenuAction::none || menus_.screen() != Screen::drills || home_active_ ||
        menus_.selected().id != value)
        throw std::runtime_error("The results card did not open its drill");
    std::fprintf(stderr, "Results pick test passed\n");
}

bool PlayerScreens::scroll_home_shelf(Rml::Element* target, int step)
{
    if (!home_active_ || screen_ != Screen::drills || !step) return false;
    for (auto* track = target; track; track = track->GetParentNode()) {
        if (!track->IsClassSet("home-track")) continue;
        const int shelf = track->GetAttribute<int>("shelf", 0);
        auto& first = home_first_card_[shelf];
        const int next = std::clamp(first + step, 0, track->GetAttribute<int>("data-last-card", 0));
        if (first == next) return false;
        first = next;
        update_ = true;
        return true;
    }
    return false;
}

bool PlayerScreens::handle_home_action(const std::string& action, Rml::Element* element)
{
    const bool cards = (screen_ == Screen::drills && home_active_) || (screen_ == Screen::results && !playlist_running());
    if (!cards || !action.starts_with("home-")) return false;
    const auto value = element->GetAttribute<Rml::String>("value", {});
    if (action == "home-standings") {
        if (!home_active_) return false;
        menus_.duel_lobby_action("standings");
    } else if (action == "home-workshop-retry") {
        home_workshop_failed_ = false;
        update_ = true;
    } else if (action == "home-workshop-play" && !workshop_play_.valid()) {
        menus_.error({});
        handle_creator_action("workshop-play", element);
        workshop_play_from_home_ = workshop_play_.valid();
        if (!workshop_play_from_home_) menus_.error(creator_status_);
    } else if (action == "home-page") {
        const int shelf = element->GetAttribute<int>("shelf", 0);
        if (shelf == 0 || shelf == 1) {
            auto* track = document_->GetElementById(shelf == 0 ? "home-recent" : "home-workshop");
            scroll_home_shelf(track, element->GetAttribute<int>("step", 0) * home_columns_);
        }
    } else if (action == "home-star" && lobby_by_code_.contains(value)) {
        auto& favorites = menus_.settings_.favorites;
        if (!std::erase(favorites, value)) favorites.push_back(value);
        menus_.save();
    } else if (action == "home-start" && lobby_by_code_.contains(value) && action_ == MenuAction::none) {
        const auto group = std::ranges::find_if(lobby_groups_, [&](const auto& group) {
            return std::ranges::find(group.versions, value, &av::sim::LobbyDrillGroup::Version::code) != group.versions.end();
        });
        if (group != lobby_groups_.end()) {
            lobby_picks_.sel = group->key;
            lobby_picks_.ver[group->key] = value;
            menus_.lobby_selection_dirty_ = false; // The card wins over the drill just played.
            lobby_load_state();
            if (sync_lobby_launch_config()) open_drill_page();
        }
    } else if (action == "home-equip") {
        const auto* weapon = catalog_.find_weapon(collection_tab_);
        if (!weapon) weapon = catalog_.find_weapon("vandal");
        if (weapon && std::ranges::find(weapon->skins, value, &SkinItem::id) != weapon->skins.end()) {
            menus_.ui_prefs_.equip_skin(weapon->id, value);
            menus_.save_ui_prefs();
        }
    } else if (action == "home-playlist" && std::ranges::find(playlists_, value, &av::sim::Playlist::id) != playlists_.end()) {
        playlist_selected_ = value;
        return handle_playlist_action("pl-start", element);
    } else {
        return false; // Refresh, Join and the bot list are handled with the shared actions.
    }
    return true;
}

// Shows the picked drill with its weapon, enemy rank and leaderboard. Start stays a separate step.
void PlayerScreens::open_drill_page()
{
    home_active_ = false;
    pending_playlist_tab_ = false;
    lobby_picker_on_show_ = false;
    lobby_duels_open_ = false;
    lobby_menu_.clear();
    lobby_picks_.map.clear();
    lobby_picks_.type.clear();
    lobby_picks_.only.clear();
    lobby_search_.clear();
    lobby_board_full_ = false;
    lobby_reveal_selection_ = true;
    menus_.set_screen(Screen::drills);
    update_ = true;
}

void PlayerScreens::update_drill_cards(Rml::Element* list)
{
    if (!list->GetNumChildren() || list->GetClientHeight() < 1 || !list->GetChild(0)->HasAttribute("data-drill")) return;
    const auto display = ui_.context().GetDimensions();
    const int columns = std::max(1, (static_cast<int>(list->GetClientWidth()) + 8) / 198);
    const int rows = display.y <= 800 ? 2 : display.y < 1180 ? 3 : display.y < 1400 ? 4 : 5;
    const int width = (static_cast<int>(list->GetClientWidth()) - (columns - 1) * 8) / columns;
    const int height = std::max(1, (static_cast<int>(list->GetClientHeight()) - (rows - 1) * 8) / rows);
    const auto size = std::format("{}:{}", width, height);
    if (list->GetAttribute<Rml::String>("data-card-size", {}) != size) {
        list->SetAttribute("data-card-size", size);
        for (int i = 0; i < list->GetNumChildren(); ++i) {
            auto* card = list->GetChild(i);
            card->SetProperty("width", std::format("{}px", width));
            card->SetProperty("height", std::format("{}px", height));
        }
    }
    const int first = static_cast<int>(list->GetScrollTop() / (height + 8)) * columns;
    const int stop = std::min(list->GetNumChildren(), first + (rows + 1) * columns);
    for (int i = first; i < stop; ++i) {
        auto* card = list->GetChild(i);
        if (card->HasAttribute("prepared")) continue;
        auto* photo = card->QuerySelector(".home-photo");
        if (!photo->HasAttribute("art-map"))
            update_pause_map_art(*photo, photo->GetAttribute<Rml::String>("data-map", {}));
        auto* minimap = card->QuerySelector(".home-minimap");
        card->SetAttribute("prepared", "");
        const auto code = card->GetAttribute<Rml::String>("data-drill", {});
        if (const auto it = lobby_by_code_.find(code); it != lobby_by_code_.end()) {
            if (const auto thumb = playlist_drill_thumb(it->second); !thumb.empty())
                minimap->SetAttribute("still", "/" + thumb);
        }
    }
}

void PlayerScreens::update_lobby()
{
    lobby_load_state();
    poll_workshop_account();
    ensure_workshop_account();
    if (auto tab = std::exchange(pending_playlist_tab_, std::nullopt)) {
        if (*tab || lobby_picks_.map == "Playlists") {
            auto* nav = document_->QuerySelector(*tab ? "[action=nav-playlists]" : "[action=nav-drills]");
            if (nav) {
                nav->SetAttribute("value", *tab ? "Playlists" : "");
                handle_lobby_action("ml-map", nav);
                lobby_load_state();
            }
        } else if (lobby_menu_ == "map") {
            start_lobby_picker_close();
        }
    }
    const bool playlists = lobby_picks_.map == "Playlists";
    document_->SetClass("home-active", home_active_);
    document_->SetClass("practice-active", practice_active_);
    document_->SetClass("lab-drills", !home_active_ && !practice_active_);
    document_->SetClass("lab-playlists", !home_active_ && !practice_active_ && playlists);
    set_text(document_, "drills-heading", t(playlists ? "Playlists" : "Drills"));
    document_->QuerySelector("[action=nav-home]")->SetClass("on", home_active_);
    document_->QuerySelector("[action=nav-practice]")->SetClass("on", practice_active_);
    document_->QuerySelector("[action=nav-playlists]")->SetClass("on", !home_active_ && !practice_active_ && playlists);
    document_->QuerySelector("[action=nav-drills]")->SetClass("on", !home_active_ && !practice_active_ && !playlists);

    const auto played = av::sim::format_hours_played(lobby_hours_.total);
    set_text(document_, "ml-hours", markup(std::format("Played {}", played)));

    const fs::path cache = lobby_cache_dir();
    const auto& profile = menus_.account_profile_;
    const auto profile_dir = menus_.account_directory();
    fs::path avatar_source;
    if (!profile.avatar_file.empty() && !profile_dir.empty())
        avatar_source = profile_dir / fs::path(profile.avatar_file);
    else if (!profile.discord_avatar.empty() && !profile_dir.empty())
        avatar_source = profile_dir / L"discord-avatar.png";
    const auto discord_avatar = profile.avatar_file.empty() ? menus_.cached_account_discord_avatar() : std::string{};
    const auto avatar_image = "/" + (discord_avatar.empty() ?
        ensure_account_avatar_png(cache, avatar_source, profile.discord_id) : discord_avatar);
    const bool signed_in = profile.signed_in;
    document_->GetElementById("profile-card")->SetClass("signed-in", signed_in);
    const auto set_avatar = [&](const char* id) {
        auto* avatar = document_->GetElementById(id);
        if (avatar && avatar->GetAttribute<Rml::String>("src", {}) != avatar_image)
            avatar->SetAttribute("src", avatar_image);
    };
    set_avatar("profile-avatar");
    set_text(document_, "profile-name", markup(signed_in ? profile.effective_name()
        : menus_.account_.signing_in() ? "Signing in..." : "Discord sign in"));
    const bool panel_open = menus_.account_panel_open();
    toggle_hidden(document_->GetElementById("account-panel"), !panel_open);
    if (panel_open) {
        set_avatar("account-panel-avatar");
        set_text(document_, "account-panel-name", markup(signed_in ? profile.effective_name() : "Profile"));
        set_text(document_, "account-panel-handle", markup(signed_in ? "@" + profile.username : "Not signed in"));
        toggle_hidden(document_->GetElementById("account-panel-signed-in"), !signed_in);
        toggle_hidden(document_->GetElementById("account-panel-signed-out"), signed_in);
        if (auto* input = dynamic_cast<Rml::ElementFormControlInput*>(
                document_->GetElementById("profile-name-input"))) {
            if (document_->GetContext()->GetFocusElement() != input && input->GetValue() != profile.display_name_override) {
                input->SetValue(profile.display_name_override);
            }
            set_text(document_, "profile-name-hint", profile.display_name_override.empty() ? markup(profile.effective_name()) : "");
        }
        set_text(document_, "account-panel-signin", menus_.account_.signing_in()
            ? "<button action='account-cancel-sign-in' class='es-control'>Cancel sign-in</button>"
            : "<button action='account-sign-in' class='es-primary'>Sign in with Discord</button>");
        const auto status = !menus_.account_status().empty() ? menus_.account_status()
            : menus_.account_.message;
        set_text(document_, "account-status", markup(status));
    }
    const bool modal = menus_.account_modal_visible();
    toggle_hidden(document_->GetElementById("account-modal"), !modal);
    if (modal) {
        if (auto* actions = document_->GetElementById("account-modal-actions")) {
            if (actions->GetInnerRML().empty()) {
                actions->SetInnerRML(
                    "<button action='account-sign-in' class='es-primary'>Sign in with Discord</button>"
                    "<button action='account-later' class='es-control'>Later</button>");
            }
        }
    }

    if (practice_active_) {
        update_lobby_board(nullptr);
        auto* maps = document_->GetElementById("practice-maps");
        if (maps->GetNumChildren() == 0) {
            constexpr std::size_t columns = 4;
            std::vector<std::string> tiles;
            for (const auto& map : menus_.maps_) {
                if (map.empty() || map == "*") continue;
                tiles.push_back(std::format(
                    "<div class='home-drill practice-card'><button class='home-drill-hit' action='practice-map' value='{}'>"
                    "<menu-clip class='home-photo' data-map='{}' aria-hidden='true'/>"
                    "<div class='practice-card-shade'></div>"
                    "<div class='practice-card-frame'></div>"
                    "<div class='practice-card-copy'><strong>{}</strong></div></button></div>",
                    markup(map), markup(map), markup(menus_.map_name(map))));
            }
            std::string rows_html;
            for (std::size_t i = 0; i < tiles.size(); i += columns) {
                rows_html += "<div class='practice-map-row'>";
                const auto end = std::min(tiles.size(), i + columns);
                for (std::size_t j = i; j < end; ++j) rows_html += tiles[j];
                for (std::size_t j = end; j < i + columns; ++j) rows_html += "<div class='practice-map-spacer'></div>";
                rows_html += "</div>";
            }
            maps->SetInnerRML(rows_html);
            Rml::ElementList photos;
            maps->QuerySelectorAll(photos, ".home-photo");
            for (auto* photo : photos) update_pause_map_art(*photo, photo->GetAttribute<Rml::String>("data-map", {}));
        }
        Rml::ElementList cards;
        maps->QuerySelectorAll(cards, "[action=practice-map]");
        if (Menus::lobby_capture_view() == "practice" && practice_map_.empty()) {
            if (cards.size() + 2 != menus_.maps_.size() || cards.empty())
                throw std::runtime_error("Practice map catalog did not render");
            handle_click(cards.front());
        } else if (practice_map_.empty() && !cards.empty()) {
            practice_map_ = cards.front()->GetAttribute<Rml::String>("value", {});
        }
        for (auto* card : cards) {
            const bool selected = card->GetAttribute<Rml::String>("value", {}) == practice_map_;
            card->SetAttribute("aria-pressed", selected ? "true" : "false");
            card->SetClass("on", selected);
        }
        auto* detail = document_->GetElementById("practice-detail");
        toggle_hidden(detail, practice_map_.empty());
        if (!practice_map_.empty() && detail->GetAttribute<Rml::String>("data-map", {}) != practice_map_) {
            detail->SetAttribute("data-map", practice_map_);
            set_text(document_, "practice-map-title", markup(menus_.map_name(practice_map_)));
            document_->GetElementById("practice-load")->SetAttribute("value", practice_map_);
            if (auto* backdrop = document_->GetElementById("lab-backdrop-art"))
                update_pause_map_art(*backdrop, practice_map_);
            if (auto* detail_art = document_->GetElementById("practice-detail-art"))
                update_pause_map_art(*detail_art, practice_map_);
            if (auto* minimap = document_->GetElementById("practice-minimap")) {
                std::string minimap_asset;
                for (const auto& candidate : {"ui/menu/maps/" + practice_map_ + "-minimap.png",
                                              "aim-maps/" + practice_map_ + ".minimap.png"}) {
                    if (ui_.has_asset(candidate)) {
                        minimap_asset = candidate;
                        break;
                    }
                }
                toggle_hidden(minimap, minimap_asset.empty());
                if (minimap_asset.empty()) minimap->RemoveProperty("decorator");
                else minimap->SetProperty("decorator", std::format("image(/{} contain)", minimap_asset));
            }
            practice_poses_ = menus_.practice_poses(practice_map_);
            std::string poses;
            for (std::size_t i = 0; i < practice_poses_.size(); ++i) {
                poses += "<div class='practice-position-row'>";
                poses += std::format(
                    "<button class='es-control' action='practice-position' index='{}' value='{}'>{} {}</button>",
                    i, markup(practice_map_), t(practice_poses_[i].incendiary ? "Incendiary lineup" : "Position"), i + 1);
                if (practice_poses_[i].incendiary && !menus_.path_.empty()) {
                    poses += std::format(
                        "<button class='es-control practice-share' action='practice-share-lineup' index='{}' value='{}'"
                        " aria-label='{} {}'>{}</button>",
                        i, markup(practice_map_), t("Share lineup"), i + 1, t("Share"));
                }
                poses += "</div>";
            }
            if (!menus_.path_.empty()) {
                poses += std::format(
                    "<button class='es-control' action='practice-import-lineup' value='{}'>{}</button>",
                    markup(practice_map_), t("Import lineup"));
            }
            const auto* visibility = static_cast<Rml::ElementFormControl*>(
                document_->GetElementById("practice-visibility"));
            const bool solo = visibility->GetValue() == "solo";
            toggle_hidden(document_->GetElementById("practice-positions"), !solo);
            toggle_hidden(document_->GetElementById("practice-positions-heading"), poses.empty() || !solo);
            set_text(document_, "practice-positions", poses);
        }
        return;
    }

    if (auto* backdrop = document_->GetElementById("lab-backdrop-art")) {
        if (!backdrop->GetAttribute<Rml::String>("art-map", {}).empty())
            update_pause_map_art(*backdrop, "");
    }

    if (home_active_) {
        // Drain a pending result and disarm the hidden board's refresh timer.
        update_lobby_board(nullptr);
        update_home();
        update_home_rooms();
        return;
    }

    const auto picker_items = av::sim::build_lobby_map_picker(
        lobby_groups_, lobby_by_code_, lobby_playlists_.enabled, lobby_playlists_.count);

    // Left Banner
    std::string active_map_id = "all";
    int active_map_count = static_cast<int>(lobby_groups_.size());
    for (const auto& item : picker_items) {
        if (!item.isCreate && ((lobby_picks_.map.empty() && item.id == "all") || item.label == lobby_picks_.map)) {
            active_map_id = item.id;
            active_map_count = item.count;
            break;
        }
    }
    lobby_committed_scene_id_ = active_map_id;
    if (auto* bimg = document_->GetElementById("ml-banner-img")) {
        if (playlists) {
            if (bimg->GetAttribute<Rml::String>("art-map", {}) != "playlists") {
                bimg->SetAttribute("art-map", "playlists");
                bimg->SetAttribute("still", "/ui/menu/home/cover-playlists.png");
                bimg->SetClass("has-art", true);
            }
        } else {
            update_pause_map_art(*bimg, active_map_id);
        }
    }
    if (auto* chevron = document_->GetElementById("ml-banner-chevron")) {
        const auto src = "/" + ensure_tool_icon_png(cache, "chev-down");
        if (chevron->GetAttribute<Rml::String>("src", {}) != src) chevron->SetAttribute("src", src);
    }
    if (auto* bico = document_->GetElementById("ml-banner-icon")) {
        bico->SetAttribute("src", "/" + ensure_map_icon_png(cache, data_, active_map_id, false));
    }
    set_text(document_, "ml-banner-name", markup(lobby_picks_.map.empty() ? std::string("All maps") : lobby_picks_.map));
    set_text(document_, "ml-banner-count", lobby_picks_.map == "Playlists"
        ? format_count_word(active_map_count, "playlist", "playlists")
        : format_count_word(active_map_count, "drill", "drills"));

    // Type Tabs
    const auto tabs = av::sim::lobby_tabs_for_map(lobby_groups_, lobby_by_code_, lobby_picks_.map);
    if (!lobby_picks_.type.empty() && std::ranges::find(tabs, lobby_picks_.type) == tabs.end()) {
        lobby_picks_.type.clear();
    }
    std::string tabs_rml;
    auto add_tab = [&](std::string_view label, std::string_view value) {
        const bool on = lobby_picks_.type == value;
        tabs_rml += std::format(
            "<button action='ml-type' value='{}' class='ml-tab {}'>{}</button>",
            html_escape(value),
            on ? "ml-tab-on es-text es-red-bottom" : "es-muted es-line",
            markup(label));
    };
    add_tab("All", "");
    for (const auto& tab_label : tabs) {
        add_tab(tab_label, tab_label);
    }
    if (!playlists) set_text(document_, "ml-tabs", tabs_rml);

    // Drill List
    const auto shown = av::sim::filter_and_sort_groups(
        lobby_groups_, lobby_by_code_, lobby_picks_.map, lobby_picks_.type,
        lobby_picks_.only, lobby_picks_.sort, lobby_search_);
    const auto* active = av::sim::lobby_selection(shown, lobby_picks_.sel);
    if (active) lobby_picks_.sel = active->key;
    std::string list_rml;
    for (const auto* group : shown) {
        const auto& entry = lobby_by_code_.at(group->code);
        const bool selected = active && group->key == active->key;
        const auto details = entry.typeLabel.empty() ? entry.mapLabel : entry.mapLabel + " \xc2\xb7 " + entry.typeLabel;
        list_rml += std::format(
            "<div class='home-drill ml-drill-card {}' data-drill='{}'><button class='home-drill-hit' action='ml-sel' value='{}' {}"
            "aria-pressed='{}'><menu-clip class='home-photo' data-map='{}' aria-hidden='true'/><menu-clip class='home-drill-shade' still='/ui/menu/home/drill-shade.png' stretch='' aria-hidden='true'/>"
            "<menu-clip class='home-minimap' stretch='' aria-hidden='true'/><div class='home-drill-copy'><strong>{}</strong><span>{}</span></div></button>"
            "<button class='home-star' action='ml-card-star' value='{}' aria-label='{}' aria-pressed='{}'><img src='/{}'/></button></div>",
            selected ? "selected" : "", markup(entry.code), html_escape(group->key), selected ? "id='ml-selected' " : "",
            selected ? "true" : "false", markup(entry.mapId), markup(group->name), markup(details), html_escape(group->key),
            group->fav ? "Remove favorite" : "Favorite", group->fav ? "true" : "false", ensure_tool_icon_png(lobby_cache_dir(), group->fav ? "star-on" : "star"));
    }
    if (!playlists) {
        auto* list = document_->GetElementById("ml-list");
        if (list_rml.empty()) list_rml = "<div class='ml-empty es-muted'>No matching drills</div>";
        if (list->GetAttribute<Rml::String>("data-rendered-rml", {}) != list_rml) {
            list->RemoveAttribute("data-card-size");
            set_text(document_, "ml-list", list_rml);
        }
    }

    const auto search_label = t(playlists ? "Search playlists" : "Search drills");
    set_text(document_, "ml-search-placeholder", markup(search_label));
    toggle_hidden(document_->GetElementById("ml-search-placeholder"), !lobby_search_.empty());
    if (auto* input = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("ml-search-input"));
        input) {
        input->SetAttribute("aria-label", search_label);
        if (input->GetValue() != lobby_search_) input->SetValue(lobby_search_);
    }
    if (auto* sic = document_->GetElementById("ml-search-ic")) {
        sic->SetAttribute("src", "/" + ensure_tool_icon_png(cache, "search"));
    }
    if (auto* clr = document_->GetElementById("ml-search-clear")) {
        toggle_hidden(clr, lobby_search_.empty());
    }
    if (auto* schev = document_->GetElementById("ml-sort-chev")) {
        const auto src = "/" + ensure_tool_icon_png(cache, "chev-down");
        if (schev->GetAttribute<Rml::String>("src", {}) != src) schev->SetAttribute("src", src);
    }
    std::string sort_label = "Recommended";
    for (const auto& [k, lbl] : kOnly) {
        if (lobby_picks_.only == k) sort_label = std::string(lbl);
    }
    if (lobby_picks_.only.empty()) {
        for (const auto& [k, lbl] : kSorts) {
            if (lobby_picks_.sort == k) sort_label = std::string(lbl);
        }
    }
    set_text(document_, "ml-sort-label", markup(sort_label));
    if (auto* sort_button = document_->GetElementById("ml-sort-btn")) {
        const auto expanded = lobby_menu_ == "sort" ? "true" : "false";
        if (sort_button->GetAttribute<Rml::String>("aria-expanded", {}) != expanded) {
            sort_button->SetAttribute("aria-expanded", expanded);
        }
    }

    if (auto* smenu = document_->GetElementById("ml-sort-menu")) {
        toggle_hidden(smenu, lobby_menu_ != "sort");
        if (lobby_menu_ == "sort") {
            std::string menu_rml;
            for (const auto& [k, lbl] : kSorts) {
                const bool on = lobby_picks_.sort == k && lobby_picks_.only.empty();
                menu_rml += std::format(
                    "<button action='ml-sort' value='{}' class='ml-sort-opt es-soft' aria-pressed='{}'>{}</button>",
                    k, on ? "true" : "false", markup(lbl));
            }
            menu_rml += "<div class='ml-menu-sep es-line'></div>";
            for (const auto& [k, lbl] : kOnly) {
                const bool on = lobby_picks_.only == k;
                menu_rml += std::format(
                    "<button action='ml-only' value='{}' class='ml-sort-opt es-soft' aria-pressed='{}'>{}</button>",
                    k, on ? "true" : "false", markup(lbl));
            }
            set_text(document_, "ml-sort-menu", menu_rml);
        }
    }

    if (lobby_menu_ == "map") {
        constexpr std::array<std::string_view, 12> poster_order{
            "infinity", "ascent", "duality", "rook", "triad", "port",
            "jam", "pitt", "juliett", "bonsai", "plummet", "canyon"};
        std::array<std::string, poster_order.size()> poster_slots;
        std::vector<std::string> extra_posters;
        std::vector<std::string> other;
        for (const auto& item : picker_items) {
            const bool selected = !item.isCreate &&
                ((lobby_picks_.map.empty() && item.id == "all") || lobby_picks_.map == item.label);
            const auto poster = std::ranges::find(poster_order, item.id);
            const bool photo = item.id != "range" && ui_.has_asset("ui/menu/maps/" + item.id + "-large.jpg");
            const std::string count = item.isCreate || item.id == "playlists" ? std::string{} :
                "<small>" + format_count_word(item.count, "drill", "drills") + "</small>";
            auto card = std::format("<button action='{}' value='{}' class='ml-map-tile {}' aria-pressed='{}'>"
                "<menu-clip class='home-photo' data-map='{}' aria-hidden='true'/><div class='ml-map-shade'></div>"
                "<div class='ml-map-focus'></div><span>{}</span>{}</button>",
                item.isCreate ? "ml-create" : "ml-map", item.id == "all" ? "" : html_escape(item.label),
                photo ? "has-art" : "", selected ? "true" : "false", markup(item.id),
                markup(item.isCreate ? t("Create drill") : item.label), count);
            if (!photo) other.push_back(std::move(card));
            else if (poster == poster_order.end()) extra_posters.push_back(std::move(card));
            else poster_slots[poster - poster_order.begin()] = std::move(card);
        }
        std::vector<std::string> posters;
        for (auto& card : poster_slots) {
            if (!card.empty()) posters.push_back(std::move(card));
        }
        for (auto& card : extra_posters) posters.push_back(std::move(card));
        const auto rows = [](const std::vector<std::string>& tiles, std::size_t columns) {
            std::string html;
            for (std::size_t i = 0; i < tiles.size(); i += columns) {
                html += "<div class='ml-map-row'>";
                const auto end = std::min(tiles.size(), i + columns);
                for (std::size_t j = i; j < end; ++j) html += tiles[j];
                for (std::size_t j = end; j < i + columns; ++j) html += "<div class='ml-map-spacer'></div>";
                html += "</div>";
            }
            return html;
        };
        auto* maps = document_->GetElementById("ml-fan-list");
        set_text(document_, "ml-fan-list", "<div class='ml-map-posters'>" + rows(posters, 6) +
            "</div><div class='ml-map-rest'>" +
            rows(other, std::clamp<std::size_t>(other.size(), 6, 8)) + "</div>");
        Rml::ElementList photos;
        maps->QuerySelectorAll(photos, ".has-art .home-photo");
        for (auto* photo : photos) update_pause_map_art(*photo, photo->GetAttribute<Rml::String>("data-map", {}));
    }

    update_playlists();
    if (lobby_picks_.map == "Playlists" || !active) update_lobby_board(nullptr);
    if (lobby_picks_.map == "Playlists") return;

    // Active Drill Stage + Controls
    toggle_hidden(document_->GetElementById("ml-act"), !active);
    toggle_hidden(document_->GetElementById("ml-tools"), !active);
    toggle_hidden(document_->GetElementById("ml-go"), !active);
    if (!active) {
        // Retain the prior pick for clearing the search, but never show its
        // preview or let a hidden result start while there are no matches.
        toggle_hidden(document_->GetElementById("ml-plan-img"), true);
        toggle_hidden(document_->GetElementById("ml-gun-popup"), true);
        if (lobby_menu_ == "gun") lobby_menu_.clear();
        lobby_stats_open_ = false;
        lobby_renaming_ = false;
        document_->GetElementById("ml-detail-photo")->SetClass("has-art", false);
        auto* photo = document_->GetElementById("ml-detail-art");
        if (!photo->GetAttribute<Rml::String>("still", {}).empty()) photo->SetAttribute("still", "");
        photo->RemoveAttribute("art-map");
        toggle_hidden(document_->GetElementById("drills-full-map"), true);
        set_text(document_, "ml-title-row", "<h2 id='ml-title'>No matching drills</h2>");
        set_text(document_, "ml-detail-fields", {});
        set_text(document_, "ml-facts", {});
        return;
    }

    const auto& entry = lobby_by_code_.at(active->code);
    const av::sim::DrillFile* loaded = cached_lobby_drill(entry);
    av::sim::DrillFile tweaked_file;
    av::sim::DrillPlan plan;
    av::sim::DrillTweaks tweaks;
    av::sim::AimRushPick rush;
    if (const auto tit = lobby_tweaks_.find(entry.code); tit != lobby_tweaks_.end()) {
        tweaks = tit->second;
    }
    if (const auto ait = lobby_aim_rush_.find(entry.code); ait != lobby_aim_rush_.end()) {
        rush = ait->second;
    }

    if (loaded) {
        tweaked_file = *loaded;
        if (av::sim::is_aim_rush_card(entry.code)) {
            av::sim::apply_aim_rush_picks(tweaked_file, rush);
        }
        av::sim::apply_drill_tweaks(tweaked_file, tweaks);
        plan = av::sim::build_drill_plan(tweaked_file.doc);
    }

    if (auto* pimg = document_->GetElementById("ml-plan-img")) {
        const std::string suffix = std::format("{}_t{}_{}_r{}_{}",
            entry.code, tweaks.seconds, tweaks.heads ? 1 : 0, rush.bots, rush.mirror ? 1 : 0);
        const bool has_map = plan.map && !plan.map->empty();
        pimg->SetClass("has-plan-art", has_map);
        auto* full = document_->GetElementById("drills-full-map");
        toggle_hidden(full, !has_map || !lobby_full_map_);
        if (!has_map && ui_.has_asset("ui/menu/maps/range-large.jpg")) {
            pimg->SetProperty("decorator", "image(/ui/menu/maps/range-large.jpg cover)");
        } else {
            const auto art = ensure_drill_plan_png(cache, data_, plan, suffix, true, *theme_);
            const auto decorator = std::format("image(/{} contain)", art);
            pimg->SetProperty("decorator", decorator);
            full->GetElementById("drills-full-map-art")->SetProperty("decorator", decorator);
        }
    }

    auto* photo = document_->GetElementById("ml-detail-art");
    update_pause_map_art(*photo, entry.mapId);
    document_->GetElementById("ml-detail-photo")->SetClass("has-art", photo->IsClassSet("has-art"));
    std::string fields = std::format("<div><span>Map</span><strong>{}</strong></div>"
        "<div><span>Type</span><strong>{}</strong></div>", markup(entry.mapLabel), markup(entry.typeLabel));
    if (plan.count > 0 && plan.people) fields += std::format("<div><span>Bots</span><strong>{}</strong></div>", plan.count);
    if (active->versions.size() == 1 && !entry.difficultyLabel.empty())
        fields += std::format("<div><span>Difficulty</span><strong>{}</strong></div>", markup(entry.difficultyLabel));
    set_text(document_, "ml-detail-fields", fields);
    set_text(document_, "ml-description", markup(entry.description));

    // Title or Inline Rename input (Creator drills)
    if (lobby_renaming_ && entry.isCreator) {
        set_text(document_, "ml-title-row",
                 std::format("<input id='ml-rename-input' type='text' maxlength='55' value='{}' "
                             "class='ml-rename-input es-raised es-red-line es-text'/>",
                             html_escape(entry.fullName)));
    } else {
        set_text(document_, "ml-title-row",
                 std::format("<h2 id='ml-title'>{}</h2>", markup(active->name)));
    }

    // Facts & Icon Tools
    std::string facts_rml;
    if (plan.count > 0 && !plan.people) {
        facts_rml += std::format("<span>{}</span>", format_count_word(plan.count, "target", "targets"));
    }
    if (plan.spots > 0 && plan.spots != plan.count) {
        facts_rml += std::format("<span>{}</span>", format_count_word(plan.spots, "spot", "spots"));
    } else if (plan.moving) {
        facts_rml += "<span>Moving</span>";
    }
    if (!entry.bestDisplay.empty()) {
        facts_rml += std::format("<span>Best <b class='es-text'>{}</b></span>", markup(entry.bestDisplay));
    }
    const double played_s = [&]() {
        const auto it = lobby_hours_.codes.find(entry.code);
        return it != lobby_hours_.codes.end() ? it->second : 0.0;
    }();
    if (played_s >= 60.0) {
        facts_rml += std::format("<span>Played <b class='es-text'>{}</b></span>",
                                 markup(av::sim::format_hours_played(played_s)));
    }
    set_text(document_, "ml-facts", facts_rml);
    std::string tools_rml;
    if (plan.map && !plan.map->empty()) {
        tools_rml += "<button action='ml-full' class='es-control'>Full map</button>";
    }
    tools_rml += std::format(
        "<button action='ml-stats' class='es-control {}'>Stats</button>",
        lobby_stats_open_ ? "es-red-wash" : "");
    tools_rml += std::format(
        "<button action='ml-fav' class='es-control' aria-pressed='{}'>{}</button>",
        active->fav ? "true" : "false", active->fav ? "Favorited" : "Favorite");
    if (!playlists_.empty())
        tools_rml += "<button action='ml-add-playlist' class='es-control'>Add to playlist</button>";
    if (entry.isCreator) {
        tools_rml += std::format(
            "<button action='ml-rename' class='ml-tool-btn {}'><img src='/{}' class='ml-tool-ic'/></button>",
            lobby_renaming_ ? "es-red-wash" : "",
            ensure_tool_icon_png(cache, "rename", lobby_renaming_));
    }
    set_text(document_, "ml-tools", tools_rml);

    // Version Switch (Play / Explore or Easy / Hard)
    std::string vers_rml;
    if (active->versions.size() > 1) {
        for (const auto& ver : active->versions) {
            const bool on = ver.code == active->code;
            vers_rml += std::format(
                "<button action='ml-ver' value='{}' class='ml-ver-btn {}'>{}</button>",
                html_escape(ver.code),
                on ? "es-text es-red-bottom" : "es-muted es-line",
                markup(ver.label));
        }
    }
    set_text(document_, "ml-vers", vers_rml);

    // Per-drill Tweaks (Round length, Headshots only, Tracking, Aim Rush Bots & Mirror)
    std::string tweaks_rml;
    if (loaded && loaded->doc.rules.duration > 0.0) {
        const int def_sec = static_cast<int>(std::llround(loaded->doc.rules.duration));
        std::vector<int> lengths(av::sim::lobby_round_lengths.begin(), av::sim::lobby_round_lengths.end());
        if (std::ranges::find(lengths, def_sec) == lengths.end()) {
            lengths.push_back(def_sec);
            std::sort(lengths.begin(), lengths.end());
        }
        const int now = tweaks.seconds > 0 ? tweaks.seconds : def_sec;
        auto it = std::ranges::find(lengths, now);
        const int idx = it != lengths.end() ? static_cast<int>(it - lengths.begin()) : 0;
        const int prev_len = lengths[std::max(0, idx - 1)];
        const int next_len = lengths[std::min<int>(static_cast<int>(lengths.size()) - 1, idx + 1)];
        tweaks_rml += std::format(
            "<div class='ml-step'>"
            "<button action='ml-len' value='{}' class='ml-step-btn es-muted' aria-label='Previous value' {}><span class='menu-chevron menu-chevron-left' aria-hidden='true'></span></button>"
            "<div class='ml-step-mid'><div class='ml-step-txt'>"
            "<span class='ml-step-val {}'>{}</span>"
            "<span class='ml-step-cap es-muted'>Round</span></div></div>"
            "<button action='ml-len' value='{}' class='ml-step-btn es-muted' aria-label='Next value' {}><span class='menu-chevron' aria-hidden='true'></span></button>"
            "</div>",
            prev_len, idx <= 0 ? "disabled" : "",
            now != def_sec ? "es-red-2" : "es-text",
            format_round_len(now),
            next_len, idx + 1 >= static_cast<int>(lengths.size()) ? "disabled" : "");
    }
    if (loaded && av::sim::heads_allowed(loaded->doc, entry.fullName)) {
        tweaks_rml += std::format(
            "<button action='ml-heads' class='ml-flag'>"
            "<span class='ml-step-val {}'>{}</span>"
            "<span class='ml-step-cap es-muted'>Headshots only</span></button>",
            tweaks.heads ? "es-red-2" : "es-text",
            tweaks.heads ? "On" : "Off");
    }
    const auto tr_kind = loaded ? av::sim::tracking_kind(loaded->doc) : av::sim::TrackingKind::none;
    if (tr_kind != av::sim::TrackingKind::none) {
        for (const auto& spec : kTrackSpecs) {
            if (tr_kind == av::sim::TrackingKind::air) {
                if (spec.key != "trSpeed" && spec.key != "trBots") continue;
            } else {
                if (spec.key == "trBots") continue;
            }
            const std::string& cur = spec.key == "trSpeed" ? tweaks.trSpeed
                : spec.key == "trDist" ? tweaks.trDist
                : spec.key == "trMove" ? tweaks.trMove
                : tweaks.trBots;
            const std::string_view now = cur.empty() ? spec.def : std::string_view(cur);
            int idx = 0;
            for (int i = 0; i < static_cast<int>(spec.choices.size()); ++i) {
                if (spec.choices[i].first == now) {
                    idx = i;
                    break;
                }
            }
            const int last_idx = static_cast<int>(spec.choices.size()) - 1;
            const auto prev_v = spec.choices[std::max(0, idx - 1)].first;
            const auto next_v = spec.choices[std::min(last_idx, idx + 1)].first;
            tweaks_rml += std::format(
                "<div class='ml-step'>"
                "<button action='ml-track' value='{}:{}' class='ml-step-btn es-muted' aria-label='Previous value' {}><span class='menu-chevron menu-chevron-left' aria-hidden='true'></span></button>"
                "<div class='ml-step-mid'><div class='ml-step-txt'>"
                "<span class='ml-step-val {}'>{}</span>"
                "<span class='ml-step-cap es-muted'>{}</span></div></div>"
                "<button action='ml-track' value='{}:{}' class='ml-step-btn es-muted' aria-label='Next value' {}><span class='menu-chevron' aria-hidden='true'></span></button>"
                "</div>",
                spec.key, prev_v, idx <= 0 ? "disabled" : "",
                now != spec.def ? "es-red-2" : "es-text",
                spec.choices[idx].second, spec.label,
                spec.key, next_v, idx >= last_idx ? "disabled" : "");
        }
    }
    if (av::sim::is_aim_rush_card(entry.code)) {
        tweaks_rml += std::format(
            "<div class='ml-step'>"
            "<button action='ml-ar-bots' value='{}' class='ml-step-btn es-muted' aria-label='Previous value' {}><span class='menu-chevron menu-chevron-left' aria-hidden='true'></span></button>"
            "<div class='ml-step-mid'><div class='ml-step-txt'>"
            "<span class='ml-step-val {}'>{}</span>"
            "<span class='ml-step-cap es-muted'>Bots</span></div></div>"
            "<button action='ml-ar-bots' value='{}' class='ml-step-btn es-muted' aria-label='Next value' {}><span class='menu-chevron' aria-hidden='true'></span></button>"
            "</div>"
            "<button action='ml-ar-mirror' class='ml-flag'>"
            "<span class='ml-step-val {}'>{}</span>"
            "<span class='ml-step-cap es-muted'>Mirror</span></button>",
            std::max(1, rush.bots - 1), rush.bots <= 1 ? "disabled" : "",
            rush.bots != 5 ? "es-red-2" : "es-text", rush.bots,
            std::min(5, rush.bots + 1), rush.bots >= 5 ? "disabled" : "",
            rush.mirror ? "es-red-2" : "es-text",
            rush.mirror ? "On" : "Off");
    }
    set_text(document_, "ml-tweaks", tweaks_rml);

    // Start Weapon button & 4-column popup
    auto* gun_btn = document_->GetElementById("ml-gun-btn");
    auto* gun_pop = document_->GetElementById("ml-gun-popup");
    const bool hide_gun = tr_kind != av::sim::TrackingKind::none || entry.weapon == "melee";
    if (gun_btn) {
        if (hide_gun) {
            gun_btn->SetProperty("display", "none");
        } else {
            gun_btn->SetProperty("display", "flex");
            const auto l_it = lobby_loadouts_.find(entry.code);
            const auto pick = l_it != lobby_loadouts_.end() ? l_it->second : av::sim::DrillLoadoutPick{};
            const auto guns = av::sim::resolve_start_guns(entry.weapon, pick);
            const std::string held = entry.buyMenu ? guns.first : entry.weapon;
            const std::string ico_rel = resolve_equipment_icon(held, [&](std::string_view path) {
                return ui_.has_asset(path);
            });
            const std::string ico_tag = ico_rel.empty()
                ? std::string{}
                : std::format("<img src='/{}' class='ml-gun-ic'/>", ico_rel);
            const std::string sec_cap = (entry.buyMenu && guns.main && guns.side != guns.ownSide)
                ? std::format("Start + {}", av::sim::lobby_weapon_name(guns.side))
                : std::string("Start weapon");
            set_text(document_, "ml-gun-btn", std::format(
                "{}<div class='ml-step-txt'><span class='ml-step-val {}'>{}</span>"
                "<span class='ml-step-cap es-muted'>{}</span></div>"
                "<img id='ml-gun-chev' src='/{}' class='ml-gun-chev'/>",
                ico_tag,
                lobby_menu_ == "gun" ? "es-red" : "es-text",
                av::sim::lobby_weapon_name(held),
                sec_cap,
                ensure_tool_icon_png(cache, "chev-down")));
        }
    }
    if (gun_pop) {
        const bool show_gun = lobby_menu_ == "gun" && !hide_gun && entry.buyMenu;
        toggle_hidden(gun_pop, !show_gun);
        if (show_gun) {
            const auto l_it = lobby_loadouts_.find(entry.code);
            const auto pick = l_it != lobby_loadouts_.end() ? l_it->second : av::sim::DrillLoadoutPick{};
            const auto guns = av::sim::resolve_start_guns(entry.weapon, pick);
            const std::string held = guns.first;
            const std::string secondary = guns.side;

            static const std::array<std::vector<GunGroup>, 4> cols{{
                {{"Sidearms", {"classic", "shorty", "frenzy", "ghost", "sheriff"}}, {"SMGs", {"stinger", "spectre"}}},
                {{"Shotguns", {"bucky", "judge"}}, {"Machine guns", {"ares", "odin"}}},
                {{"Rifles", {"bulldog", "guardian", "phantom", "vandal"}}},
                {{"Snipers", {"marshal", "outlaw", "operator"}}},
            }};
            std::string cols_rml = "<div class='ml-gun-cols'>";
            for (const auto& col : cols) {
                cols_rml += "<div class='ml-gun-col'>";
                for (const auto& grp : col) {
                    cols_rml += std::format("<div class='ml-gun-head es-muted'>{}</div>", grp.heading);
                    for (const auto w : grp.weapons) {
                        const bool is_on = (w == held || w == secondary);
                        const bool is_side = (w == secondary && guns.main && *guns.main != secondary);
                        const std::string ico = resolve_equipment_icon(w, [&](std::string_view path) {
                            return ui_.has_asset(path);
                        });
                        const std::string img = ico.empty()
                            ? std::string{}
                            : std::format("<img src='/{}' class='ml-gun-opt-ic'/>", ico);
                        cols_rml += std::format(
                            "<button action='ml-gun' value='{}' class='ml-gun-opt es-control {}'>"
                            "<span>{}</span>{}{}</button>",
                            w, is_on ? "es-red-wash" : "",
                            av::sim::lobby_weapon_name(w),
                            is_side ? "<span class='ml-gun-side-tag es-muted'>Side</span>" : "",
                            img);
                    }
                }
                cols_rml += "</div>";
            }
            cols_rml += "</div>";
            const bool customized = !pick.gun.empty() || !pick.other.empty() || !pick.hold.empty();
            cols_rml += std::format(
                "<div class='ml-gun-foot'>"
                "<button action='ml-gun' value='reset' class='ml-gun-reset es-soft' {}>Use drill weapon</button>"
                "</div>",
                customized ? "" : "disabled");
            set_text(document_, "ml-gun-popup", cols_rml);
        }
    }

    // Enemy Rank Stepper
    if (auto* rank_el = document_->GetElementById("ml-rank-step")) {
        if (tr_kind != av::sim::TrackingKind::none) {
            rank_el->SetProperty("display", "none");
        } else {
            rank_el->SetProperty("display", "flex");
            const auto r_it = lobby_ranks_.find(entry.code);
            const std::string picked = r_it != lobby_ranks_.end() ? r_it->second : std::string{};
            const auto info = loaded
                ? av::sim::drill_rank_info(loaded->doc, entry.type, entry.fullName, picked)
                : av::sim::RankEligibility{};
            const std::string rank_id = info.rank.empty() ? std::string("gold") : info.rank;
            int idx = 4;
            for (int i = 0; i < static_cast<int>(av::sim::lobby_rank_ids.size()); ++i) {
                if (av::sim::lobby_rank_ids[i] == rank_id) {
                    idx = i;
                    break;
                }
            }
            const std::string rank_lbl = info.eligible
                ? av::sim::lobby_rank_name(rank_id)
                : (info.made.empty() ? std::string("Target") : info.made);
            const std::string ico_rel = "studio/icons/ranks/" + rank_id + ".png";
            const std::string rank_img = (info.eligible && rank_id != "off" && ui_.has_asset(ico_rel))
                ? std::format("<img src='/{}' class='ml-step-ic'/>", ico_rel)
                : std::string{};
            const std::string rank_cls = "es-rank-" + rank_id;
            const auto prev_r = av::sim::lobby_rank_ids[std::max(0, idx - 1)];
            const auto next_r = av::sim::lobby_rank_ids[std::min(9, idx + 1)];
            const char* sub_cap = info.eligible ? "Enemy rank" : "Only you shoot";
            set_text(document_, "ml-rank-step", std::format(
                "<button action='ml-rank' value='{}' class='ml-step-btn es-muted' aria-label='Previous value' {}><span class='menu-chevron menu-chevron-left' aria-hidden='true'></span></button>"
                "<div class='ml-step-mid ml-rank-mid'>{}<div class='ml-step-txt'>"
                "<span class='ml-step-val {}'>{}</span>"
                "<span class='ml-step-cap es-muted'>{}</span></div></div>"
                "<button action='ml-rank' value='{}' class='ml-step-btn es-muted' aria-label='Next value' {}><span class='menu-chevron' aria-hidden='true'></span></button>",
                prev_r, (!info.eligible || idx <= 0) ? "disabled" : "",
                rank_img,
                info.eligible ? rank_cls : "es-muted",
                markup(rank_lbl),
                sub_cap,
                next_r, (!info.eligible || idx >= 9) ? "disabled" : ""));
        }
    }

    if (auto* go_ic = document_->GetElementById("ml-go-ic")) {
        go_ic->SetAttribute("src", "/" + ensure_tool_icon_png(cache, "go"));
    }

    // Stats Drawer. Keep it mounted until both the shade and panel motions end.
    auto* stats_el = document_->GetElementById("ml-stats");
    const bool stats_moving =
        lobby_stats_fade_.moving(lobby_motion_now_) || lobby_stats_fade_.value(lobby_motion_now_) > 0.001 ||
        lobby_stats_panel_.moving(lobby_motion_now_) || lobby_stats_panel_.value(lobby_motion_now_) > 0.001;
    toggle_hidden(stats_el, !lobby_stats_open_ && !stats_moving);
    if (lobby_stats_open_) {
        const auto runs = av::sim::recent_lobby_runs(entry, lobby_drill_runs_);
        std::string stats_rml;
        const std::string sub = build_runs_summary_sub(runs.size(), played_s, entry);
        stats_rml += std::format(
            "<div class='ml-stats-head'>"
            "<div class='ml-stats-title-wrap'>"
            "<h2 id='ml-stats-title' class='es-text'>{}</h2>"
            "<span id='ml-stats-meta' class='ml-stats-meta es-muted'>{}</span>"
            "</div>"
            "<button action='ml-stats-close' class='ml-tool-btn es-control'>"
            "<img src='/{}' class='ml-tool-ic'/></button></div>",
            markup(active->name), markup(sub), ensure_tool_icon_png(cache, "close"));

        const bool timed = entry.timeBased;
        const auto best = timed ? entry.bestTime : entry.bestScore;
        if (best && !runs.empty()) {
            const std::string chart_src = ensure_stats_chart_png(cache, entry.code, runs, timed, *best);
            stats_rml += std::format(
                "<div class='ml-stats-chart-box es-stage'>"
                "<img src='/{}' class='ml-stats-chart-img'/>"
                "<div class='ml-chart-best'><span class='es-muted'>Best</span>"
                "<span class='es-red-2'>{}</span></div>"
                "{}"
                "</div>",
                chart_src,
                entry.bestDisplay,
                runs.size() > 1
                    ? "<span class='ml-chart-old es-dim'>Oldest</span>"
                      "<span class='ml-chart-new es-dim'>Latest</span>"
                    : std::string{});

            stats_rml += "<div class='ml-stats-runs'>";
            for (auto it = runs.rbegin(); it != runs.rend(); ++it) {
                const std::string date = it->playedAt.size() >= 10 ? it->playedAt.substr(0, 10) : it->playedAt;
                stats_rml += std::format(
                    "<div class='ml-stats-run-row es-panel es-line'>"
                    "<span class='{}'>{}</span>"
                    "<span class='es-text'>{}</span>"
                    "<span class='es-muted'>{:.1f} s</span>"
                    "<span class='es-dim'>{}</span></div>",
                    it->rank.empty() ? "es-muted" : "es-rank-" + html_escape(it->rank),
                    it->rank.empty() ? std::string{} : markup(av::sim::lobby_rank_name(it->rank)),
                    format_score(timed ? it->time : it->score, timed),
                    it->time,
                    markup(date));
            }
            stats_rml += "</div>";
        }
        set_text(document_, "ml-stats-pan", stats_rml);
    }

    update_lobby_board(&entry);
}

void PlayerScreens::update_lobby_board(const av::sim::LobbyDrillEntry* entry)
{
    if (lobby_board_request_.valid() && lobby_board_request_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        LobbyBoard board{nullptr, lobby_board_token_};
        try { board.scores = lobby_board_request_.get(); }
        catch (const std::exception& error) { av::log(av::LogLevel::warning, std::string("Leaderboard failed: ") + error.what()); }
        // A failed reload keeps the scores already on screen.
        if (const auto it = lobby_boards_.find(lobby_board_pending_); board.scores.is_null() && it != lobby_boards_.end())
            it->second.at = board.at;
        else lobby_boards_[lobby_board_pending_] = std::move(board);
    }
    lobby_board_due_ = std::chrono::steady_clock::time_point::max();
    if (entry && action_ != MenuAction::start) sync_lobby_launch_config();
    const bool shown = entry && has_leaderboard(*entry);
    toggle_hidden(document_->GetElementById("ml-board"), !shown);
    toggle_hidden(document_->GetElementById("ml-goal"), !shown);
    document_->GetElementById("ml-stage")->SetClass("board-on", shown);
    if (!shown) return;

    const auto& code = entry->code;
    const bool same_drill = lobby_board_code_ == code;
    if (!same_drill) {
        lobby_board_code_ = code;
        lobby_board_status_.clear();
        workshop_play_stale_ = true;
        if (const auto it = lobby_boards_.find(code); it != lobby_boards_.end() && it->second.scores.is_null()) lobby_boards_.erase(it);
    }
    const auto token = workshop_session_ ? workshop_session_->token : std::string{};
    auto it = lobby_boards_.find(code);
    if (it != lobby_boards_.end() && it->second.token != token) {
        lobby_boards_.erase(it);
        it = lobby_boards_.end();
    }
    const auto& capture = Menus::lobby_capture_view();
    const bool stale = it == lobby_boards_.end() || std::chrono::steady_clock::now() >= it->second.at + std::chrono::seconds(10);
    if (stale && (capture.empty() || capture == "watch") && !lobby_board_request_.valid()) {
        lobby_board_pending_ = code;
        lobby_board_token_ = token;
        try { lobby_board_request_ = std::async(std::launch::async, [code, token] { return av::workshop::scores(code, token); }); }
        catch (...) { it = lobby_boards_.emplace(code, LobbyBoard{nullptr, token}).first; it->second.at = std::chrono::steady_clock::now(); }
    }
    if (it != lobby_boards_.end() && capture.empty() && !lobby_board_request_.valid())
        lobby_board_due_ = it->second.at + std::chrono::seconds(10);

    const bool signed_in = workshop_session_ && !workshop_session_->token.empty() && workshop_session_->account_id;
    const bool signing_in = workshop_sign_in_.valid() || workshop_identity_.valid();
    const bool loaded = it != lobby_boards_.end() && !it->second.scores.is_null();
    const auto* scores = loaded ? &it->second.scores : nullptr;
    const int players = scores ? scores->at("playerCount").get<int>() : 0;
    const auto* best = scores && signed_in && !scores->at("best").is_null() ? &scores->at("best") : nullptr;
    const int own_rank = best ? best->at("rank").get<int>() : 0;
    const bool full = lobby_board_full_;

    const auto row_rml = [&](const nlohmann::json& row, bool own, const std::string& extra) {
        const int rank = row.at("rank").get<int>();
        const double seconds = row.at("seconds").get<double>();
        const auto whole = static_cast<long long>(seconds);
        const auto time = seconds < 60 ? std::format("{:.1f} s", seconds) : std::format("{}:{:02}", whole / 60, whole % 60);
        std::string watch;
        const bool run = rank <= 10 && row.contains("run") && row.at("run").is_boolean() && row.at("run").get<bool>();
        if (full || run) {
            watch = std::format("<span class='ml-board-watch'>{}</span>", run
                ? std::format("<button action='ml-board-watch' place='{0}' player='{1}' score='{2}' class='es-control' aria-label='Watch {1}'>Watch</button>",
                    rank, markup(row.at("name").get<std::string>()), row.at("score").get<double>()) : std::string{});
        }
        return std::format("<div class='ml-board-row{}'><span class='ml-board-rank'>#{}</span><span class='ml-board-name'>{}{}</span>{}"
            "<span class='ml-board-score'>{}</span><span class='ml-board-time'>{}</span><span class='ml-board-acc'>{}%</span>{}</div>",
            own ? " own" : "", rank, markup(row.at("name").get<std::string>()), own ? " (you)" : "", extra,
            format_score(row.at("score").get<double>(), false), time,
            std::lround(row.at("accuracy").get<double>() * 100), watch);
    };

    auto* board = document_->GetElementById("ml-board");
    board->SetClass("full", full);
    document_->GetElementById("ml-stage")->SetClass("board-full", full);
    set_text(document_, "ml-board-count", players ? std::format("{} {}, last 14 days", format_score(players, false), players == 1 ? "player" : "players") : "");
    set_text(document_, "ml-board-toggle", full ? "Close" : "Full leaderboard");
    toggle_hidden(document_->GetElementById("ml-board-toggle"), !full && !players);
    toggle_hidden(document_->GetElementById("ml-board-cols"), !full || !players);
    std::string rows;
    if (scores) {
        const auto& top = scores->at("top");
        for (std::size_t i = 0; i < top.size() && (full || i < 3); ++i)
            rows += row_rml(top[i], top[i].at("rank") == own_rank, {});
    }
    auto* list = document_->GetElementById("ml-board-rows");
    const float scroll = same_drill ? list->GetScrollTop() : 0.0f;
    const bool rows_changed = set_text_if_changed(*list, rows);
    const bool pinned = best && (full || own_rank > 3);
    set_text(document_, "ml-board-own", pinned
        ? row_rml(*best, true, std::format("<span class='ml-board-top'>Top {}%</span>",
            std::max(1, static_cast<int>(std::ceil(own_rank * 100.0 / std::max(players, 1)))))) : "");
    std::string note = lobby_board_status_;
    if (note.empty()) {
        if (it == lobby_boards_.end()) note = "Loading...";
        else if (!loaded) note = "The leaderboard could not be loaded.";
        else if (!players) note = signed_in ? "No scores yet. Finish a round to be first." : "No scores yet.";
        else if (!signed_in && !signing_in)
            note = menus_.account_profile_.signed_in ? "Leaderboard sign in failed. Sign out and in again at the top right." : "Sign in with Discord to get on the board.";
        else if (signed_in && !best) note = "Finish a round to get on the board.";
        else if (full) note = "Pauses, pre-aim aids and changed settings don't count.";
    }
    set_text(document_, "ml-board-note", markup(note));
    if (full) {
        // The header and own row make room for the scroll bar so the columns line up.
        document_->UpdateDocument();
        board->SetClass("scrolls", list->GetScrollHeight() > list->GetClientHeight() + 1.0f);
        if (rows_changed) list->SetScrollTop(scroll);
    }

    auto goal = lobby_board_note_;
    if (goal.empty() && signed_in && loaded) {
        if (!players) goal = "Be the first on the leaderboard.";
        else if (!best) goal = "Finish a round to get on the leaderboard.";
        else if (own_rank == 1) goal = std::format("You're #1. Beat your {}.", format_score(best->at("score").get<double>(), false));
        else goal = std::format("Score {} to take #1.", format_score(scores->at("top").at(0).at("score").get<double>() + 1, false));
    }
    if (const auto& origin = menus_.launch_config_.workshop; origin && origin->share_replay) goal += " If you finish in the top 10, your replay will be posted publicly.";
    set_text(document_, "ml-goal", markup(goal));
}

bool PlayerScreens::handle_lobby_action(const std::string& action, Rml::Element* element)
{
    if (screen_ != Screen::drills) {
        return false;
    }
    const fs::path dir = lobby_data_dir();
    const std::string val = element->GetAttribute<Rml::String>("value", {});

    if (action == "practice-share-lineup" || action == "practice-import-lineup") {
        if (!practice_active_ || val != practice_map_ || practice_map_.empty() ||
            action_ != MenuAction::none || menus_.path_.empty()) return true;
        const bool sharing = action == "practice-share-lineup";
        const auto index = element->GetAttribute<int>("index", -1);
        if (sharing && (index < 0 || static_cast<std::size_t>(index) >= practice_poses_.size() ||
                        !practice_poses_[index].incendiary)) return true;
        const auto file = pick_practice_lineup_file(static_cast<HWND>(menus_.window_), sharing);
        if (file.empty()) return true;
        try {
            if (sharing) {
                save_player_json(file, practice_lineup_file(val, practice_poses_[index]));
            } else {
                // A single shared pose is small. Bound the read before parsing the file.
                std::array<char, 4097> contents;
                std::ifstream stream(file, std::ios::binary);
                stream.read(contents.data(), contents.size());
                if (!stream.eof() || stream.bad()) throw std::runtime_error("Cannot read lineup file");
                const auto pose = read_practice_lineup_file(
                    nlohmann::json::parse(contents.data(), contents.data() + stream.gcount()), val);
                if (!pose) {
                    menus_.error(t("Choose an AIMVAL lineup for this map."));
                    return true;
                }
                if (std::ranges::any_of(practice_poses_, [&](const PracticePose& saved) {
                    return saved.incendiary && saved.feet == pose->feet &&
                           std::remainder(saved.view.yaw, 2 * std::numbers::pi) == pose->view.yaw &&
                           saved.view.pitch == pose->view.pitch;
                })) {
                    menus_.error(t("This lineup is already saved."));
                    return true;
                }
                const auto folder = menus_.path_.parent_path() / "practice-positions" / val;
                const auto destination = folder / std::format("{}-{}.json",
                    std::chrono::system_clock::now().time_since_epoch().count(), GetCurrentProcessId());
                save_player_json(destination, practice_lineup_file(val, *pose));
                document_->GetElementById("practice-detail")->RemoveAttribute("data-map");
            }
            menus_.error({});
        } catch (const std::exception&) {
            menus_.error(sharing ? t("Could not share this lineup.") : t("Could not import this lineup."));
        }
        return true;
    }

    if (handle_playlist_action(action, element)) return true;

    if (action == "ml-board-full") {
        lobby_board_full_ = !lobby_board_full_;
        return true;
    }
    if (action == "ml-board-watch") {
        if (workshop_play_.valid() || action_ != MenuAction::none) return true;
        try {
            watch_workshop_run(lobby_board_code_, element->GetAttribute<int>("place", 0),
                element->GetAttribute<Rml::String>("player", ""), element->GetAttribute<double>("score", 0));
            lobby_board_status_ = "Loading replay...";
        } catch (const std::exception& error) { lobby_board_status_ = std::string("Could not play the replay: ") + error.what(); }
        return true;
    }
    if (action == "ml-toggle-map") {
        if (lobby_menu_ == "map" && lobby_picker_closing_) {
            // Rapid reversal reopens from the displayed wipe progress.
            lobby_picker_closing_ = false;
            lobby_intro_.reopen(lobby_motion_now_, lobby_motion_enabled_);
            return true;
        }
        if (lobby_menu_ == "map") {
            start_lobby_picker_close();
            Menus::configure_lobby_capture({});
            return true;
        }
        lobby_menu_ = "map";
        lobby_picker_closing_ = false;
        Menus::configure_lobby_capture({});
        return true;
    }
    if (action == "ml-toggle-sort") {
        lobby_menu_ = (lobby_menu_ == "sort") ? "" : "sort";
        return true;
    }
    if (action == "ml-toggle-gun") {
        lobby_menu_ = (lobby_menu_ == "gun") ? "" : "gun";
        return true;
    }
    if (action == "ml-toggle-duels") {
        lobby_duels_open_ = !lobby_duels_open_;
        return true;
    }
    if (action == "ml-map") {
        if (!lobby_picks_.sel.empty()) {
            lobby_picks_.at[lobby_picks_.map] = lobby_picks_.sel;
        }
        lobby_picks_.map = val;
        lobby_search_.clear();
        if (auto* input = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("ml-search-input"))) input->SetValue("");
        lobby_picks_.type.clear();
        lobby_picks_.only.clear();
        if (const auto it = lobby_picks_.at.find(lobby_picks_.map); it != lobby_picks_.at.end()) {
            lobby_picks_.sel = it->second;
        }
        start_lobby_picker_close();
        lobby_nav_fade_pending_ = true;
        av::sim::save_lobby_picks(dir / "lobby-picks.json", lobby_picks_);
        return true;
    }
    if (action == "ml-create") {
        lobby_menu_.clear();
        menus_.return_to_ = screen_;
        menus_.set_screen(Screen::creator);
        return true;
    }
    if (action == "ml-type") {
        lobby_picks_.type = val;
        lobby_menu_.clear();
        lobby_nav_fade_pending_ = true;
        av::sim::save_lobby_picks(dir / "lobby-picks.json", lobby_picks_);
        return true;
    }
    if (action == "ml-sort") {
        lobby_picks_.sort = val;
        lobby_picks_.only.clear();
        lobby_menu_.clear();
        lobby_nav_fade_pending_ = true;
        av::sim::save_lobby_picks(dir / "lobby-picks.json", lobby_picks_);
        return true;
    }
    if (action == "ml-only") {
        lobby_picks_.only = (lobby_picks_.only == val) ? "" : val;
        lobby_menu_.clear();
        lobby_nav_fade_pending_ = true;
        av::sim::save_lobby_picks(dir / "lobby-picks.json", lobby_picks_);
        return true;
    }
    if (action == "ml-search-clear") {
        lobby_search_.clear();
        lobby_nav_fade_pending_ = true;
        if (auto* inp = dynamic_cast<Rml::ElementFormControlInput*>(document_->GetElementById("ml-search-input"))) {
            inp->SetValue("");
        }
        return true;
    }
    if (action == "ml-sel") {
        lobby_picks_.sel = val;
        lobby_picks_.at[lobby_picks_.map] = val;
        lobby_renaming_ = false;
        // Duels sits where the drill's weapon, rank and leaderboard show.
        lobby_duels_open_ = false;
        lobby_menu_.clear();
        lobby_nav_fade_pending_ = true;
        av::sim::save_lobby_picks(dir / "lobby-picks.json", lobby_picks_);
        return true;
    }
    if (action == "ml-ver") {
        lobby_picks_.ver[lobby_picks_.sel] = val;
        lobby_menu_.clear();
        av::sim::save_lobby_picks(dir / "lobby-picks.json", lobby_picks_);
        return true;
    }
    if (action == "ml-full") {
        lobby_full_map_ = !lobby_full_map_;
        return true;
    }
    if (action == "ml-stats") {
        lobby_stats_open_ = !lobby_stats_open_;
        lobby_menu_.clear();
        return true;
    }
    if (action == "ml-stats-close") {
        lobby_stats_open_ = false;
        Menus::configure_lobby_capture({});
        return true;
    }
    if (action == "ml-add-playlist") {
        auto playlist = std::ranges::find(playlists_, playlist_selected_, &av::sim::Playlist::id);
        if (playlist == playlists_.end() && !playlists_.empty()) playlist = playlists_.begin();
        const auto group = std::ranges::find(lobby_groups_, lobby_picks_.sel, &av::sim::LobbyDrillGroup::key);
        if (playlist != playlists_.end() && group != lobby_groups_.end()) {
            playlist->items.push_back({group->code, 1});
            av::sim::save_playlists(dir / "es-playlists-v1.json", playlists_);
            if (auto* button = document_->QuerySelector("[action=ml-add-playlist]"))
                button->SetInnerRML(markup("Added to " + playlist->name));
            return false;
        }
        return true;
    }
    if (action == "ml-card-star") {
        if (const auto group = std::ranges::find(lobby_groups_, val, &av::sim::LobbyDrillGroup::key); group != lobby_groups_.end()) {
            av::sim::toggle_lobby_favorite(*group, menus_.settings_.favorites);
            menus_.save();
        }
        return true;
    }
    if (action == "ml-fav") {
        for (const auto& g : lobby_groups_) {
            if (g.key != lobby_picks_.sel) continue;
            av::sim::toggle_lobby_favorite(g, menus_.settings_.favorites);
            menus_.save();
            break;
        }
        return true;
    }
    if (action == "ml-rename") {
        lobby_renaming_ = !lobby_renaming_;
        return true;
    }
    if (action == "ml-len") {
        for (const auto& g : lobby_groups_) {
            if (g.key != lobby_picks_.sel) continue;
            const auto& entry = lobby_by_code_.at(g.code);
            const auto* df = cached_lobby_drill(entry);
            const int def_sec = df ? static_cast<int>(std::llround(df->doc.rules.duration)) : 0;
            int chosen = 0;
            try { chosen = std::stoi(val); } catch (...) { return true; }
            auto& t = lobby_tweaks_[g.code];
            t.seconds = (chosen == def_sec) ? 0 : chosen;
            t = av::sim::clean_drill_tweaks(t);
            av::sim::save_drill_tweaks(dir / "drill-tweaks.json", lobby_tweaks_);
            break;
        }
        return true;
    }
    if (action == "ml-heads") {
        for (const auto& g : lobby_groups_) {
            if (g.key != lobby_picks_.sel) continue;
            auto& t = lobby_tweaks_[g.code];
            t.heads = !t.heads;
            t = av::sim::clean_drill_tweaks(t);
            av::sim::save_drill_tweaks(dir / "drill-tweaks.json", lobby_tweaks_);
            break;
        }
        return true;
    }
    if (action == "ml-track") {
        const auto colon = val.find(':');
        if (colon == std::string::npos) return true;
        const std::string key = val.substr(0, colon);
        const std::string v = val.substr(colon + 1);
        for (const auto& g : lobby_groups_) {
            if (g.key != lobby_picks_.sel) continue;
            auto& t = lobby_tweaks_[g.code];
            if (key == "trSpeed") t.trSpeed = v;
            else if (key == "trDist") t.trDist = v;
            else if (key == "trMove") t.trMove = v;
            else if (key == "trBots") t.trBots = v;
            t = av::sim::clean_drill_tweaks(t);
            av::sim::save_drill_tweaks(dir / "drill-tweaks.json", lobby_tweaks_);
            break;
        }
        return true;
    }
    if (action == "ml-ar-bots") {
        for (const auto& g : lobby_groups_) {
            if (g.key != lobby_picks_.sel) continue;
            int n = 5;
            try { n = std::stoi(val); } catch (...) {}
            auto& p = lobby_aim_rush_[g.code];
            p.bots = n;
            p = av::sim::clean_aim_rush_pick(p);
            av::sim::save_aim_rush_picks(dir / "aim-rush.json", lobby_aim_rush_);
            break;
        }
        return true;
    }
    if (action == "ml-ar-mirror") {
        for (const auto& g : lobby_groups_) {
            if (g.key != lobby_picks_.sel) continue;
            auto& p = lobby_aim_rush_[g.code];
            p.mirror = !p.mirror;
            p = av::sim::clean_aim_rush_pick(p);
            av::sim::save_aim_rush_picks(dir / "aim-rush.json", lobby_aim_rush_);
            break;
        }
        return true;
    }
    if (action == "ml-gun") {
        for (const auto& g : lobby_groups_) {
            if (g.key != lobby_picks_.sel) continue;
            const auto& entry = lobby_by_code_.at(g.code);
            const auto next = av::sim::toggle_start_gun(entry.weapon, lobby_loadouts_[g.code], val);
            if (next == av::sim::DrillLoadoutPick{}) {
                lobby_loadouts_.erase(g.code);
            } else {
                lobby_loadouts_[g.code] = next;
            }
            av::sim::save_drill_loadouts(dir / "start-weapons.json", lobby_loadouts_);
            if (val == "reset") {
                lobby_menu_.clear();
            }
            break;
        }
        return true;
    }
    if (action == "ml-rank") {
        for (const auto& g : lobby_groups_) {
            if (g.key != lobby_picks_.sel) continue;
            if (av::sim::is_lobby_rank(val)) {
                lobby_ranks_[g.code] = val;
                av::sim::save_enemy_ranks(dir / "enemy-ranks.json", lobby_ranks_);
            }
            break;
        }
        return true;
    }
    if (action == "ml-start" || action == "quick-start") {
        lobby_menu_.clear();
        select_lobby_result(0, true);
        return true;
    }

    return false;
}

bool PlayerScreens::handle_lobby_input(Rml::Element* element, bool commit_or_enter)
{
    if (screen_ != Screen::drills || !element) {
        return false;
    }
    if (handle_playlist_input(element, commit_or_enter)) return true;
    const std::string& id = element->GetId();
    if (id == "ml-search-input") {
        auto* inp = dynamic_cast<Rml::ElementFormControl*>(element);
        if (!inp) return false;
        if (inp->GetValue() == lobby_search_) return true;
        lobby_search_ = inp->GetValue();
        lobby_reveal_selection_ = true;
        lobby_nav_fade_pending_ = true;
        update_ = true;
        return true;
    }
    if (id == "ml-rename-input") {
        if (!commit_or_enter || !lobby_renaming_) {
            return true;
        }
        auto* inp = dynamic_cast<Rml::ElementFormControl*>(element);
        std::string next_name = inp ? inp->GetValue() : std::string{};
        std::string trimmed;
        bool last_space = true;
        for (unsigned char ch : next_name) {
            if (std::isspace(ch)) {
                if (!last_space) trimmed.push_back(' ');
                last_space = true;
            } else {
                trimmed.push_back(static_cast<char>(ch));
                last_space = false;
            }
        }
        while (!trimmed.empty() && trimmed.back() == ' ') trimmed.pop_back();
        lobby_renaming_ = false;
        if (!trimmed.empty()) {
            for (const auto& g : lobby_groups_) {
                if (g.key != lobby_picks_.sel) continue;
                const auto& entry = lobby_by_code_.at(g.code);
                if (!entry.isCreator) break;
                const fs::path file = creator_folder() / entry.file;
                try {
                    auto j = av::read_json(file);
                    j.at("item").at("name") = trimmed;
                    // Refresh only after a complete, atomic replacement. Otherwise a
                    // buffered write can make the directory scan drop this drill.
                    save_player_json(file, j);
                    lobby_scene_cache_.erase(entry.code);
                    menus_.refresh_creator_drills();
                    menus_.lobby_selection_dirty_ = true;
                } catch (const std::exception& error) {
                    menus_.error(std::string("Rename failed: ") + error.what());
                }
                break;
            }
        }
        update_ = true;
        return true;
    }
    return false;
}

void PlayerScreens::select_lobby_result(int step, bool start)
{
    if (lobby_picks_.map == "Playlists" || action_ != MenuAction::none) return;
    // Text changes and Enter can arrive before the next draw. Resolve against
    // the same filtered list used by the renderer, never the old selected menu.
    const auto shown = av::sim::filter_and_sort_groups(
        lobby_groups_, lobby_by_code_, lobby_picks_.map, lobby_picks_.type,
        lobby_picks_.only, lobby_picks_.sort, lobby_search_);
    const auto* selected = av::sim::lobby_selection(shown, lobby_picks_.sel, step);
    if (!selected ||
        std::ranges::find(menus_.drills_, selected->code, &Drill::id) == menus_.drills_.end()) return;
    lobby_picks_.sel = selected->key;
    lobby_picks_.at[lobby_picks_.map] = selected->key;
    lobby_reveal_selection_ = true;
    update_ = true;
    if (start && sync_lobby_launch_config()) action_ = MenuAction::start;
}

void PlayerScreens::handle_lobby_search_keydown(Rml::Event& event)
{
    auto* input = dynamic_cast<Rml::ElementFormControl*>(event.GetTargetElement());
    if (!input || input->GetId() != "ml-search-input" || lobby_picks_.map == "Playlists" ||
        import_.document || lobby_renaming_ || lobby_stats_open_ ||
        lobby_picker_visible_ || !lobby_menu_.empty() ||
        event.GetParameter("ctrl_key", false) || event.GetParameter("shift_key", false) ||
        event.GetParameter("alt_key", false) || event.GetParameter("meta_key", false)) return;
    const auto key = static_cast<Rml::Input::KeyIdentifier>(event.GetParameter("key_identifier", 0));
    const bool start = key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER;
    if (!start && key != Rml::Input::KI_UP && key != Rml::Input::KI_DOWN) return;
    event.StopPropagation();
    lobby_search_ = input->GetValue();
    const int step = key == Rml::Input::KI_UP ? -1 : key == Rml::Input::KI_DOWN ? 1 : 0;
    select_lobby_result(step, start);
}

bool PlayerScreens::handle_lobby_keydown(Rml::Event& event)
{
    if (screen_ != Screen::drills) {
        return false;
    }
    const auto key = static_cast<Rml::Input::KeyIdentifier>(
        event.GetParameter("key_identifier", 0));
    if (key == Rml::Input::KI_ESCAPE) {
        if (dismiss_lobby_overlay()) {
            event.StopPropagation();
            return true;
        }
    }
    return false;
}

// Escape closes the innermost lobby overlay. Called both from the RmlUi key
// event and from the window-level escape path, which consumes Escape before
// RmlUi sees it.
bool PlayerScreens::dismiss_lobby_overlay()
{
    if (screen_ != Screen::drills) return false;
    if (lobby_full_map_) {
        lobby_full_map_ = false;
        toggle_hidden(document_->GetElementById("drills-full-map"), true);
        return true;
    }
    if (lobby_renaming_) {
        lobby_renaming_ = false;
        update_ = true;
        return true;
    }
    if (lobby_stats_open_) {
        lobby_stats_open_ = false;
        update_ = true;
        return true;
    }
    if (lobby_menu_ == "map") {
        start_lobby_picker_close();
        update_ = true;
        return true;
    }
    if (!lobby_menu_.empty()) {
        lobby_menu_.clear();
        update_ = true;
        return true;
    }
    if (lobby_board_full_ && !home_active_ && lobby_picks_.map != "Playlists") {
        lobby_board_full_ = false;
        update_ = true;
        return true;
    }
    if (lobby_picks_.map == "Playlists" && (playlist_summary_ || playlist_history_open_)) {
        leave_playlist_history();
        update_ = true;
        return true;
    }
    if (lobby_picks_.map == "Playlists" && (playlist_delete_pending_ || playlist_picking_ || playlist_editing_)) {
        if (playlist_delete_pending_) playlist_delete_pending_ = false;
        else if (playlist_picking_ && !playlist_pick_map_.empty()) playlist_pick_map_.clear();
        else if (playlist_picking_) playlist_picking_ = false;
        else playlist_editing_ = false;
        update_ = true;
        return true;
    }
    return false;
}


} // namespace aimval
