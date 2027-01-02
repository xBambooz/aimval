#pragma once

#include <deque>
#include <map>

#include "av/sim/buy_menu.hpp"
#include "av/net/deathmatch_phase.hpp"
#include "av/sim/studio.hpp"

#include "player_settings.hpp"
#include "movement_feedback.hpp"
#include "preaim_summary.hpp"
#include "updates.hpp"
#include "ui_preferences.hpp"
#include "av/sim/drill_history.hpp"
#include "av/sim/lobby_data.hpp"
#include "combat_report.hpp"
#include "lobby_chat.hpp"
#include "home_social.hpp"
#include "chat_hud.hpp"
#include "match_chat_history.hpp"
#include "match_chat_settings.hpp"
#include "duel_account.hpp"
#include "duel_directory.hpp"
#include "account_profile.hpp"
#include "match_overlay.hpp"
#include "practice_timeline.hpp"
#include "practice_pose.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct ImGuiContext;
namespace av { class D3D11Renderer; }
namespace av::sim { struct DrillResult; }
namespace av::client { class DrillRecording; }

namespace aimval {

class QuickHostSession;

enum class Screen { drills, settings, collection, calibration, agent_picker, creator, pause, results,
                    playing, loading, connecting, online, online_hud, duel_setups, duel_lobby,
                    servers, combat_report, match_overlay, buy_menu, duel_summary, server_agent_picker };
enum class MenuAction { none, start, resume, finish, leave, quit, connect, update_restart, swap_agent };
enum class MatchOverlayAction {
    none, resume, settings, collection, collection_back, leave, pause, unpause, change_map, back_to_lobby, end_session,
    report_server, skip, flag_stuck, flag_seen, flag_angle, flag_other, spectate, play, practice_agent
};

struct MatchOverlayRequest {
    MatchOverlayAction action{};
    std::string map;
};

// Display name for a bound key code, as the settings screen shows it.
std::string key_name(unsigned vk);

struct MatchOverlayControls {
    bool host{}, paused{}, duel{};
    bool map_picker{};
    std::string map, status;
    std::vector<std::string> available_maps;
    std::uint32_t scene{}, scene_limit{};
    bool can_spectate{}, spectating{};
    std::string report_label;
    std::string practice_code;
    std::uint8_t practice_agents{};
    std::string practice_agent;
    bool operator==(const MatchOverlayControls&) const = default;
};

struct RoomRequest {
    std::string code, map, mode, bot, weapon;
    nlohmann::json preview;
    std::string ticket;
    std::string opponent_name;
    // Solo bot on this PC: in process, no lobby, no sockets, no account.
    bool local{};
    std::string solo_agent;
    std::string server_agent;
    bool private_room{};
};

enum class HostRoomRoute { duel_lobby, open_duels, quick_host, deathmatch, solo_official, solo_local };

constexpr HostRoomRoute host_room_route(std::string_view mode, std::string_view format, bool friend_pc, bool bot_pc)
{
    if (mode == "deathmatch") return HostRoomRoute::deathmatch;
    if (mode == "solo") return bot_pc ? HostRoomRoute::solo_local : HostRoomRoute::solo_official;
    if (friend_pc) return HostRoomRoute::quick_host;
    return format == "open" ? HostRoomRoute::open_duels : HostRoomRoute::duel_lobby;
}

struct Drill {
    std::string id, name, map, type, weapon, file;
    std::int64_t play_count{};
    std::int64_t sort_order{};
    std::string description;
    bool buy_menu{true};
    double duration{};
    bool track_no_fire{false};
    bool is_creator{false};
    std::optional<PracticePose> practice_pose;
};

struct WorkshopOrigin {
    av::sim::DrillFile published;
    std::string code;
    std::string account_id;
    bool ranked{};
    bool share_replay{};
    std::shared_ptr<av::client::DrillRecording> replay;
    // Ships with the game, so there is no Workshop download to compare it with.
    bool builtin{};
    std::string replay_name;
    std::optional<double> replay_score;
};

struct CreatorRecordingLaunch {
    av::sim::DrillFile file;
    Drill drill;
    av::sim::StudioDrill bot;
    av::sim::StudioDrill start;

};

// Immutable title/source inputs for one local loading screen. In particular
// taking a Workshop replay origin clears the live selection before loading ends.
struct LoadingDrillSelection {
    Drill drill;
    std::string start_weapon;
    std::optional<av::sim::DrillTweaks> tweaks;
    std::optional<av::sim::AimRushPick> aim_rush;
    bool authored_preview = true;
};

struct DrillLaunchConfig {
    std::string start_weapon;
    std::string secondary_weapon;
    std::string primary_weapon;
    std::string rank_id;
    std::optional<av::sim::DrillTweaks> tweaks;
    std::optional<av::sim::AimRushPick> aim_rush;
    std::optional<WorkshopOrigin> workshop;
    std::optional<WorkshopOrigin> played_workshop;
    // Restarting the same Workshop drill counts like the first round. A watched replay never does.
    void restart_workshop() { if (!workshop) workshop = played_workshop; }
    std::optional<WorkshopOrigin> take_workshop_origin(std::string_view file) {
        auto origin = std::move(workshop);
        workshop.reset();
        if (origin && !origin->builtin && file != "workshop-" + origin->code + ".json") origin.reset();
        played_workshop.reset();
        if (origin && !origin->replay) played_workshop = origin;
        return origin;
    }
};

inline constexpr std::array<std::string_view, 9> rank_ids{
    "iron", "bronze", "silver", "gold", "platinum", "diamond", "ascendant", "immortal", "radiant"
};
// Keep drill ranks unchanged. Duel selections have additional pro-inspired profiles.
inline constexpr std::array<std::string_view, 14> duel_bot_ids{
    "iron", "bronze", "silver", "gold", "platinum", "diamond", "ascendant", "immortal", "radiant",
    "nrg-ethan", "nrg-mada", "nrg-skuba", "nrg-eeiu", "nrg-zekken"};
inline constexpr std::array<std::string_view, 14> duel_bot_labels{
    "Iron", "Bronze", "Silver", "Gold", "Platinum", "Diamond", "Ascendant", "Immortal", "Radiant",
    "NRG Ethan (inspired)", "NRG mada (inspired)", "NRG skuba (inspired)",
    "NRG eeiu (inspired)", "NRG zekken (inspired)"};
// Put pro opponents first in the presentation only; persisted indices remain stable.
inline constexpr std::array<std::size_t, 14> duel_bot_display_order{
    9, 10, 11, 12, 13, 0, 1, 2, 3, 4, 5, 6, 7, 8};
inline std::string_view duel_bot_label(std::string_view id)
{
    for (std::size_t i = 0; i < duel_bot_ids.size(); ++i)
        if (duel_bot_ids[i] == id) return duel_bot_labels[i];
    return id;
}

struct DrillResult {
    double seconds{};
    std::optional<double> score;
    std::optional<double> hit_rate;
    std::array<std::optional<double>, rank_ids.size()> best_scores{};
    std::optional<std::uint64_t> kills;
    std::optional<std::uint64_t> shots;
    std::optional<std::uint64_t> hits;
    std::optional<std::uint64_t> headshots;
    std::string end_reason;
    int rank{-1};
    std::optional<av::sim::DrillHistory::RunSummary> saved_run;
    bool timed_records{};
    std::optional<MovementFeedback> movement_summary;
    std::optional<av::client::PreaimSummary> preaim_summary;
    [[nodiscard]] std::string record_text(double value) const;
};

class PlayerScreens;

// Whether the VALORANT import opens over the lobby on this run.
enum class StartupImport {
    off, new_player, returning_player, capture, capture_preview,
    welcome_news, welcome_online, welcome_tips, welcome_import
};

struct BuyState {
    std::string gun{"vandal"};
    std::string armor;
    // Scene defaults, marked on their tiles. Empty in Duels.
    av::sim::BuyOriginal original;
    std::string carry;
    std::string notice;
    std::string key{"B"};
    bool deathmatch = false, guns_only = false;
    av::net::DeathmatchPhase deathmatch_phase = av::net::DeathmatchPhase::any;
    bool operator==(const BuyState& other) const
    {
        return gun == other.gun && armor == other.armor && carry == other.carry
            && notice == other.notice && key == other.key && deathmatch == other.deathmatch
            && guns_only == other.guns_only && deathmatch_phase == other.deathmatch_phase && original.gun == other.original.gun
            && original.armor == other.original.armor;
    }
};

class Menus {
public:
    static void configure_duel_panel(std::wstring lobby, bool capture,
                                     std::optional<std::array<int, 2>> capture_size);
    static void configure_combat_report_fixture(bool enabled);
    static void configure_duel_summary_fixture(bool enabled);
    static void configure_lobby_capture(std::string view);
    static void configure_account_capture(std::string view);
    bool directory_capture_ready();
    bool capture_open_control(std::string_view selector);
    [[nodiscard]] const AccountProfile& account_profile() const { return account_profile_; }
    [[nodiscard]] bool account_signed_in() const { return account_profile_.signed_in; }
    // The token of a finished sign in. Never opens a browser.
    static std::string official_account_token();
    Screen replay_return{Screen::creator};
    [[nodiscard]] bool account_modal_visible() const;
    [[nodiscard]] bool account_panel_open() const { return account_panel_open_; }
    [[nodiscard]] const std::string& account_status() const { return account_status_; }
    [[nodiscard]] std::filesystem::path account_directory() const { return path_.parent_path(); }
    [[nodiscard]] std::string duel_identity_name() const;
    void account_action(std::string_view action, const std::string& value = {});
    void account_refresh_profile();
    void account_choose_avatar();
    void account_reset_avatar();
    static std::string_view lobby_capture_view();
    static void configure_startup_import(StartupImport);
    static StartupImport startup_import();
    [[nodiscard]] bool should_auto_restart(bool player_died) const;
    // The map of the drill the player is most likely to start next, or empty.
    [[nodiscard]] std::string likely_drill_map() const;
    Menus(const av::D3D11Renderer&, void* window, std::filesystem::path file,
          PlayerSettings, Screen initial, int initial_tab, bool use_rml,
          std::optional<std::string> movement_ruleset = {});
    ~Menus();
    Menus(const Menus&) = delete;
    Menus& operator=(const Menus&) = delete;

    MenuAction draw(const av::D3D11Renderer&, double fov, bool reflex_available);
    void set_amd_anti_lag_available(bool available) noexcept { amd_anti_lag_available_.store(available); }
    [[nodiscard]] bool amd_anti_lag_available() const noexcept { return amd_anti_lag_available_.load(); }
    void escape();
    void open_agent_picker();
    void set_screen(Screen next);
    void open_server_agent_picker();
    void open_match_agent_picker(std::uint8_t mask, std::string_view current);
    [[nodiscard]] bool match_agent_picker_open() const
    {
        return screen_ == Screen::server_agent_picker && server_agent_caller_ == Screen::playing;
    }
    [[nodiscard]] std::string_view server_agent_choice() const { return server_agent_choice_; }
    void set_practice_held_key(const std::string& key) { practice_held_key_ = key; }

    void open_match_overlay();
    void close_match_overlay();
    void request_match_overlay(MatchOverlayAction action, std::string map = {});
    [[nodiscard]] MatchOverlayRequest poll_match_overlay();
    void set_match_controls(MatchOverlayControls value);
    [[nodiscard]] MatchOverlayControls match_controls();
    [[nodiscard]] bool match_overlay_open() const { return match_overlay_open_.load(); }
    [[nodiscard]] bool match_overlay_visible() const { return match_overlay_visible_.load(); }
    bool cancel_host_map_picker() { return host_map_picker_open_.exchange(false); }
    [[nodiscard]] bool match_settings() const { return match_settings_.load(); }
    void open_match_settings();
    bool match_collection() const { return match_overlay_.collection; }
    bool open_match_collection();
    void return_from_collection();
    void return_from_settings();
    void draw_match_overlay(const av::D3D11Renderer&, double fov, bool reflex_available);
    void open_buy_menu();
    void close_buy_menu();
    [[nodiscard]] bool buy_menu_open() const { return buy_menu_open_.load(); }
    [[nodiscard]] bool buy_menu_visible() const { return buy_menu_open_.load(); }
    void set_buy_state(BuyState state);
    [[nodiscard]] BuyState buy_state() const;
    void request_buy(std::string item);
    [[nodiscard]] std::string poll_buy();
    void request_buy_hover() { buy_hovered_ = true; }
    [[nodiscard]] bool poll_buy_hover() { return buy_hovered_.exchange(false); }
    void request_buy_close(unsigned key = 0);
    void open_match_chat(MatchChatScope scope = MatchChatScope::match);
    void close_match_chat();
    [[nodiscard]] bool match_chat_open() const { return match_chat_open_.load(); }
    [[nodiscard]] const MatchChatEditor& match_chat_editor() const { return match_chat_editor_; }
    [[nodiscard]] bool match_chat_settings_open() const { return match_chat_settings_open_; }
    std::string_view chat_client();
    std::string chat_player_name() const;
    void add_chat_presence(nlohmann::json& request);
    LobbyChat::Added absorb_chat_presence(nlohmann::json& result);
    void resolve_chat_command(MatchChatMessage& message, bool match_available, std::string& error);
    void restore_chat_send(const MatchChatMessage& message);
    void confirm_chat_send(const MatchChatMessage& message);
    bool chat_quiet(std::string_view sender) const;
    void clear_match_quiet();
    LobbyChat private_chat;
    ChatFeatures chat_features;
    std::vector<ChatPerson> chat_people;
    std::string chat_find, chat_reply_target, chat_reply_name, chat_last_sender;
    std::optional<std::pair<MatchChatScope, int>> chat_expanded;
    std::optional<MatchChatMessage> chat_deferred;
    bool chat_deferred_ready{};
    std::chrono::steady_clock::time_point chat_deferred_until{};
    bool chat_people_open{};
    int chat_clear{};
    void set_chat_settings_viewport(ChatSettingsViewport viewport, const ChatHudLayout& layout, int generation);
    void absorb_chat_servers(const nlohmann::json& response);
    void join_chat_server(const std::string& code);
    void request_chat_servers(nlohmann::json& request, const LobbyChat& history) const;
    void finish_chat_report(const MatchChatMessage& message);
    void publish_chat_view(ChatHudView& view, int length);
    [[nodiscard]] NameGradient supporter_gradient() const { return gradient_; }
    void count_chat_unread(MatchChatScope scope, int count);
    void remember_chat_authors(const LobbyChat& history, LobbyChat::Added added);
    std::vector<ChatLiveServer> chat_servers;
    std::string chat_current_server;
    bool chat_online{};
    bool take_home_chat_sound() { return std::exchange(home_chat_sound_, false); }
    std::optional<std::pair<std::string, bool>> chat_join;
    [[nodiscard]] MatchChatScope match_chat_scope() const { return match_chat_scope_; }
    void enable_match_chat_key(bool enabled, bool match_available = false)
    {
        match_chat_key_enabled_ = enabled;
        match_chat_available_ = match_available;
    }
    [[nodiscard]] bool take_match_chat_capture()
    {
        return std::exchange(match_chat_key_capture_, false) || match_chat_open();
    }
    // The message Enter submitted, once; empty when none is waiting.
    [[nodiscard]] std::optional<MatchChatMessage> take_scoped_match_chat()
    {
        return std::exchange(match_chat_outbox_, std::nullopt);
    }
    [[nodiscard]] std::string take_match_chat()
    {
        auto message = take_scoped_match_chat();
        return message ? std::move(message->text) : std::string{};
    }
    [[nodiscard]] std::optional<unsigned> poll_buy_close();
    // {weapons: {id: stats}, armor: {kind: [points, absorb, pool]}}
    [[nodiscard]] const nlohmann::json& buy_data() const { return buy_data_; }
    [[nodiscard]] unsigned buy_opens() const { return buy_opens_; }
    void remember_drill_buy(const std::string& drill, std::string_view item,
                            const av::sim::BuyOriginal& original);
    void draw_buy_menu(const av::D3D11Renderer&, double fov, bool reflex_available);
    void set_language(std::string_view code);
    void results(DrillResult value);
    void set_practice_timeline(PracticeTimeline value) { practice_timeline_ = std::move(value); practice_playback_.reset(); replay_open_ = false; replay_speed_ = 1; replay_last_ns_ = 0; }
    [[nodiscard]] const PracticeTimeline& practice_timeline() const { return practice_timeline_; }
    [[nodiscard]] const PracticePlayback& practice_playback() const { return practice_playback_; }
    [[nodiscard]] bool replay_open() const { return replay_open_; }
    void select_drill(std::string_view file);
    bool select_workshop_drill(WorkshopOrigin origin);
    [[nodiscard]] bool has_workshop_replay() const { return workshop_replay_.has_value(); }
    void submit_workshop_score(const WorkshopOrigin& origin, const av::sim::DrillResult& result, std::shared_ptr<const av::client::DrillRecording> recording);
    // Re-reads the player's Creator drills beside the lobby catalog.
    void refresh_creator_drills();
    bool message(unsigned, std::uintptr_t, std::intptr_t);
    void finish_creator_recording(const CreatorRecordingLaunch& launch, std::optional<nlohmann::json> take);
    [[nodiscard]] std::optional<CreatorRecordingLaunch> take_creator_launch()
    {
        return std::exchange(creator_launch_, std::nullopt);
    }
    void recording_selection(const Drill* drill) { recording_selection_ = drill ? std::optional<Drill>(*drill) : std::nullopt; }
    const Drill& selected() const {
        if (practice_selection_) return *practice_selection_;
        if (workshop_replay_) return workshop_replay_->selection;
        return recording_selection_ ? *recording_selection_ : drills_.at(selected_);
    }
    const DrillLaunchConfig& drill_launch_config() const {
        static const DrillLaunchConfig practice;
        if (practice_selection_) return practice;
        return recording_selection_ || workshop_replay_ ? recording_launch_config_ : launch_config_;
    }
    std::optional<WorkshopOrigin> take_workshop_origin();
    std::function<MenuAction(std::string_view)> practice_action;
    void store_practice_pose(const av::sim::PlayerState& player);
    void store_practice_pose(const PracticePose& pose);
    void select_practice_pose(const PracticePose& pose) { if (practice_selection_) practice_selection_->practice_pose = pose; }
    std::string practice_hint;
    bool practice_can_find{};
    bool practice_has_result{};

    const PlayerSettings& settings() const { return settings_; }
    // The launch flag applies to this session only; it is never saved.
    [[nodiscard]] std::string movement_ruleset() const
    {
        return movement_ruleset_for_session(settings_, session_movement_ruleset_);
    }
    const UiPreferences& ui_prefs() const { return ui_prefs_; }
    void equip_collection_skin(const std::string& weapon, const std::string& skin)
    {
        ui_prefs_.equip_skin(weapon, skin);
        save_ui_prefs();
    }
    std::function<bool(const std::string&, const std::string&, std::string)> try_practice_skin;
    std::function<void(const std::string&)> match_collection_agent;
    const CombatReport& combat_report() const { return combat_report_; }
    void set_combat_report(CombatReport value) { combat_report_ = std::move(value); }
    void duel_summary(av::sim::DuelSessionSummary value) { duel_summary_ = std::move(value); }
    void close_duel_summary(bool rematch = false);
    bool duel_rematch_pending{};
    Screen screen() const { return screen_; }
    bool open() const { return screen_ != Screen::playing; }
    [[nodiscard]] std::string creator_map() const;
    void draw_loading(av::D3D11Renderer&, bool vsync);
    void draw_connecting(av::D3D11Renderer&, bool vsync);

private:
    void draw_load_screen(av::D3D11Renderer&, Screen, bool vsync);
    void draw_load_fallback(av::D3D11Renderer&);
    std::string load_key_;

public:
    void draw_online_hud(const av::D3D11Renderer&, const std::string& status);
    void draw_combat_report(const av::D3D11Renderer&, const CombatReport&, float opacity);
    RoomRequest room_request;
    nlohmann::json party_command, party_state, servers;
    std::string duel_name{"Player"};
    // Takes the name the lobby confirmed. A name the player applied is also written to
    // settings.json so it survives a relaunch.
    void adopt_duel_name(const std::string& name);
    int duel_own_color{};
    int duel_opponent_color{1};
    std::string duel_own_agent{"vulcan"};
    std::string duel_opponent_agent{"vulcan"};
    void duel_lobby_action(std::string_view action, const std::string& value = {});
    // Sends a lobby chat line. False when it was not queued (empty, no chat on the lobby service,
    // or another lobby command is waiting), so the caller keeps the text in its field.
    bool duel_lobby_chat(const std::string& text);
    LobbyChat duel_chat;
    struct PlayerMenu {
        static constexpr int width = 254, height = 34;
        int x{}, y{}, hover{-1};
        std::string name;
        std::vector<std::string> rows;
        bool operator==(const PlayerMenu&) const = default;
    } player_menu;
    void refresh_party();
    void refresh_duel_panel();
    void copy_match_code(bool invite = false);
    std::unique_ptr<QuickHostSession> quick_host;
    // Rollout availability comes from the lobby (caps op), never from the client environment.
    [[nodiscard]] bool quick_host_enabled() const;
    [[nodiscard]] bool quick_host_guest_ok() const;
    [[nodiscard]] bool quick_host_public_ok() const;
    [[nodiscard]] bool guest_can_join(const std::string& text) const;
    // True once when a solo party Start was turned into a local bot match.
    [[nodiscard]] bool take_local_start() { return std::exchange(local_start_, false); }
    void start_quick_host(bool public_room, std::size_t capacity = 2);
    void start_quick_host(RoomRequest request, bool public_room, std::size_t capacity);
    [[nodiscard]] bool quick_host_arena_ok() const;
    void start_quick_join(const std::string& invite);
    void cancel_quick_host();
    void copy_quick_invite();
    [[nodiscard]] bool quick_host_active() const;
    [[nodiscard]] std::string quick_host_status() const;
    [[nodiscard]] bool quick_host_has_invite() const;
    bool connecting{};
    bool party_busy{};
    // Destination of the loading screen; empty means the selected drill or room request.
    std::string connecting_map;
    std::optional<LoadingDrillSelection> loading_drill;
    std::uint64_t loading_drill_serial{};
    int loading_step{};
    // Real readiness marker; cosmetic motion never changes it.
    float loading_fill{-1};
    bool using_rml() const { return use_rml_ && bool(player_screens_); }
    [[nodiscard]] std::string equipped_buddy(std::string_view weapon) const;
    void error(std::string value) { error_ = std::move(value); }
    UpdateWatcher update_watcher;
    std::string dismissed_update;
    void save_for_update() { save(); }

private:
    friend class PlayerScreens;
    static void open_discord();
    static bool button(const char* text, float width = 120, bool primary = false);
    void save();
    void save_ui_prefs();
    MenuAction drill_list();
    void settings_page(double fov, bool reflex_available);
    void keybinds();
    const char* map_name(const std::string&) const;
    void poll_duel_panel();
    void poll_home_social(bool chat_open, MatchChatScope scope, bool people);
    bool send_home_chat(MatchChatMessage message, bool request_people = true);
    void account_request(nlohmann::json body, std::string revoke = {});
    struct HomeStanding { std::string name, avatar_key, avatar; std::uint64_t wins{}; };
    static std::string standing_avatar_key(const nlohmann::json& row);
    std::future<std::vector<HomeStanding>> fetch_home_standings() const;
    static std::vector<HomeStanding> cache_home_avatars(std::vector<HomeStanding> rows);
    std::string cached_account_discord_avatar() const;
    void poll_account();
    void cancel_login();
    void finish_sign_in();
    void apply_account_profile(const nlohmann::json& profile);
    void persist_account_profile();
    void server_back();
    void cancel_server_agent_picker();
    MenuAction confirm_server_agent();
    Screen server_agent_caller_{Screen::online};
    std::vector<std::string_view> server_agent_options_;
    std::string_view server_agent_choice_;
    MenuAction launch_panel_duel(bool solo);
    void duel_lobby_settings(nlohmann::json changes);
    void duel_lobby_timing(std::string_view freeze, std::string_view limit);
    void draw_duel_lobby_settings();
    void open_duel_history(std::size_t index);
    void publish_match_overlay();
    void clear_match_messages();
    struct OverlayMessage {
        unsigned message{};
        std::uintptr_t wp{};
        std::intptr_t lp{};
    };

    void* window_;
    ImGuiContext* context_{};
    std::filesystem::path path_;
    std::filesystem::path ui_prefs_path_;
    PlayerSettings settings_;
    PlayerSettings default_settings_;
    std::optional<std::string> session_movement_ruleset_;
    UiPreferences ui_prefs_;
    Screen screen_;
    Screen return_to_{Screen::drills};
    std::string practice_held_key_;
    std::vector<Drill> drills_;
    std::vector<std::string> maps_;
    std::vector<std::string> map_names_;
    std::size_t selected_{};
    std::size_t catalog_size_{};
    int map_{}, type_{};
    int settings_tab_{};
    bool select_tab_{true};
    bool only_favorites_{};
    std::string binding_;
    unsigned bind_slot_{};
    bool changed_binding_{};
    bool escape_{};
    std::array<char, 32> room_code_{};
    std::array<char, 16> party_freeze_{}, party_limit_{};
    std::string party_timing_key_;
    std::array<char, 97> duel_name_input_{};
    bool duel_name_apply_pending_{};
    int room_rank_{};
    struct DuelPanelUpdate {
        nlohmann::json list;
        nlohmann::json quick_caps;
        std::optional<std::array<av::sim::DuelStats, 2>> stats;
        std::vector<av::sim::DuelSceneRecord> history;
    };
    directory::Probes probes_;
    std::stop_source duel_probe_stop_;
    std::future<directory::Probes> duel_probe_request_;
    std::future<DuelPanelUpdate> duel_list_request_;
    home_social::GlobalFeed home_global_feed_;
    std::future<nlohmann::json> home_count_request_, home_chat_request_;
    std::chrono::steady_clock::time_point home_count_due_, home_chat_due_;
    std::optional<std::uint64_t> home_player_count_;
    bool home_chat_sound_{};
    bool home_count_checked_{}, home_count_live_{}, home_chat_checked_{};
    std::optional<MatchChatMessage> home_chat_queued_, home_chat_sending_, home_chat_restore_;
    std::string home_chat_error_;
    std::size_t home_private_unread_{};
    bool home_whisper_waiting_{};
    DuelAccount account_;
    NameGradients standings_styles_;
    AccountProfile account_profile_;
    bool account_panel_open_{};
    std::string account_status_;
    std::string account_capture_view_;
    std::future<void> avatar_download_;
    Screen server_caller_{Screen::online};
    bool standings_from_home_{};
    bool open_standings_pending_{};
    std::string server_map_, server_sort_{"ping"}, selected_code_;
    int server_abilities_{};
    bool server_open_{}, server_descending_{};
    std::chrono::steady_clock::time_point duel_list_at_{};
    nlohmann::json duel_list_;
    std::array<av::sim::DuelStats, 2> duel_stats_{};
    std::vector<av::sim::DuelSceneRecord> duel_history_;
    std::vector<std::pair<std::string, std::vector<std::string>>> duel_weapon_tiers_;
    bool duel_list_failed_{}, duel_refresh_pending_{}, duel_return_to_drills_{};
    std::string duel_panel_code_;
    bool duel_quick_relay_only_{true};
    nlohmann::json quick_caps_;
    bool local_start_{};
    std::future<void> party_leave_;
    bool start_party_bot_locally();
    void resolve_room_loadout(RoomRequest& request) const;
    std::string error_;
    DrillResult result_;
    PracticeTimeline practice_timeline_;
    PracticePlayback practice_playback_;
    bool replay_open_ = false;
    double replay_speed_ = 1;
    std::uint64_t replay_last_ns_ = 0;
    CombatReport combat_report_;
    MatchOverlayState match_overlay_;
    std::atomic_bool amd_anti_lag_available_{};
    std::atomic_bool match_overlay_open_{};
    std::atomic_bool match_overlay_visible_{};
    std::atomic_bool match_settings_{};
    std::mutex match_message_mutex_;
    MatchOverlayRequest match_request_;
    MatchOverlayControls match_controls_;
    std::atomic_bool host_map_picker_open_{};
    std::string match_map_selection_;
    std::vector<OverlayMessage> match_messages_;
    std::atomic_bool buy_menu_open_{};
    std::atomic_bool match_chat_open_{};
    bool match_chat_key_enabled_{}, match_chat_key_capture_{};
    bool match_chat_available_{};
    MatchChatScope match_chat_scope_{};
    MatchChatEditor match_chat_editor_;
    std::array<std::string, 3> chat_drafts_;
    std::vector<std::string> chat_sent_;
    std::deque<MatchChatMessage> chat_failures_;
    std::vector<ChatPerson> chat_authors_;
    std::size_t chat_sent_index_{};
    std::string chat_recall_draft_;
    std::map<std::string, std::chrono::steady_clock::time_point, std::less<>> chat_quiet_players_;
    void switch_chat_scope(MatchChatScope scope);
    void submit_chat_draft();
    bool match_chat_settings_open_{};
    bool supporter_{}, gradient_open_{}, gradient_dragging_{};
    int gradient_point_{};
    NameGradient gradient_{}, gradient_draft_{name_gradient_presets[0]};
    std::optional<NameGradient> pending_gradient_;
    ChatRect gradient_wheel_;
    std::string gradient_error_;
    std::mutex chat_settings_viewport_mutex_;
    ChatSettingsViewport chat_settings_viewport_;
    ChatHudLayout chat_layout_;
    std::atomic_int chat_generation_{};
    ChatInputState chat_input_;
    ChatHit chat_selected_;
    ChatRect chat_drag_track_;
    ChatGroup chat_group_{};
    int chat_tab_{-1}, chat_reply_line_{}, chat_people_scroll_{};
    float chat_pointer_x_{-1}, chat_pointer_y_{-1};
    std::array<int, 3> chat_unread_{};
    std::string chat_join_code_;
    std::chrono::steady_clock::time_point chat_join_until_{};
    bool chat_report_confirm_{};
    bool chat_mouse(unsigned message, WPARAM wp, LPARAM lp, bool history_only = false);
    std::string paste_chat() const;
    void copy_chat(std::string_view text) const;
    void click_chat(ChatHit hit);
    std::optional<MatchChatMessage> match_chat_outbox_;
    mutable std::mutex buy_mutex_;
    std::string buy_request_;
    std::atomic<unsigned> buy_opens_{};
    std::optional<unsigned> buy_close_request_;
    std::atomic_bool buy_hovered_{};
    BuyState buy_state_;
    nlohmann::json buy_data_;
    std::optional<av::sim::DuelSessionSummary> duel_summary_;
    DrillLaunchConfig launch_config_;
    struct WorkshopReplayLaunch {
        Drill selection;
        WorkshopOrigin origin;
    };
    std::optional<WorkshopReplayLaunch> workshop_replay_;
    std::optional<Drill> recording_selection_;
    std::optional<Drill> practice_selection_;
    std::vector<PracticePose> practice_poses(std::string_view map) const;
    DrillLaunchConfig recording_launch_config_{};
    std::optional<CreatorRecordingLaunch> creator_launch_;
    std::unique_ptr<PlayerScreens> player_screens_;
    bool lobby_selection_dirty_{};
    bool use_rml_{};
};

}
