#pragma once

#include "menu_select.hpp"
#include "menu_theme.hpp"

#include "av/ui/rml_context.hpp"
#include "av/sim/collision.hpp"
#include "av/sim/lobby_data.hpp"
#include "av/sim/playlist.hpp"
#include "av/sim/studio.hpp"
#include "collection_catalog.hpp"
#include "creator_map.hpp"
#include "i18n.hpp"
#include "lobby_art.hpp"
#include "lobby_motion.hpp"
#include "buy_menu_view.hpp"
#include "menus.hpp"
#include "migration.hpp"
#include "valorant_preview.hpp"
#include "../services/workshop.hpp"

#include <RmlUi/Core/EventListener.h>

#include <optional>
#include <array>
#include <chrono>
#include <cstdint>
#include <future>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Rml { class ElementDocument; }

namespace aimval {

inline bool workshop_play_current(bool stale, bool creator, bool open, bool idle,
                                  std::string_view request_token, std::string_view current_token) {
    return !stale && creator && open && idle && request_token == current_token;
}

inline bool workshop_score_identity_current(const std::optional<av::workshop::WorkshopSession>& session,
                                            std::string_view account_id) {
    return session && !session->token.empty() && session->account_id &&
           !session->account_id->empty() && !account_id.empty() && *session->account_id == account_id;
}

inline std::optional<std::string> consume_workshop_ticket(nlohmann::json& response) {
    if (!response.is_object()) return std::nullopt;
    auto it = response.find("runTicket");
    if (it == response.end()) return std::nullopt;
    std::optional<std::string> ticket;
    if (it->is_string()) ticket = it->get<std::string>();
    response.erase(it);
    if (!ticket || ticket->size() != 64 || ticket->find_first_not_of("0123456789abcdef") != std::string::npos)
        return std::nullopt;
    return ticket;
}

class CreatorDetailed;
class CollectionPreviewLoader;
struct CalibrationRuntime;
void register_creator_detail_element();


// Windows motion preference; AIMVAL_REDUCED_MOTION=1 forces motion off, 0 forces it on.
[[nodiscard]] bool ui_reduced_motion();
// Puts the icon for its action in front of each text button. Buttons keep one set by their own markup.
void add_button_icons(Rml::Element& element);

// S12 (Playlists) seam: disabled until S12 merges into sync/1.5.0.
struct LobbyPlaylistsHook {
    bool enabled = false;
    int count = 0;
};

class PlayerScreens final : private Rml::EventListener {
public:
    static constexpr int chat_settings_tab = 7;
    void suspend_menu_clips() { ui_.suspend_clips(); }
    PlayerScreens(Menus&, const av::D3D11Renderer&);
    void submit_workshop_score(const WorkshopOrigin& origin, const av::sim::DrillResult& result, std::shared_ptr<const av::client::DrillRecording> recording);
    void add_coach_playlist(std::string coach, std::vector<std::string> codes);
    ~PlayerScreens();
    MenuAction draw(const av::D3D11Renderer&, Screen, bool escape, double fov,
                    bool reflex_available, float combat_report_opacity = 1);
    bool message(unsigned, std::uintptr_t, std::intptr_t);
    bool dismiss_menu_select();
    void scroll_home_chat(std::uintptr_t wp, std::intptr_t lp);
    bool capture_open_control(std::string_view selector);
    const I18nCatalog& locale_catalog() const { return i18n_; }
    bool standings_avatars_pending() const { return standings_avatar_request_.valid(); }
    void release_collection_preview();
    void draw_online_hud(const av::D3D11Renderer&, const std::string&);
    [[nodiscard]] std::string creator_place() const;
    [[nodiscard]] std::string equipped_buddy(std::string_view weapon) const;
    void finish_creator_recording(const CreatorRecordingLaunch& launch, std::optional<nlohmann::json> take);
    [[nodiscard]] bool playlist_running() const { return playlist_running_ && !playlist_paused_; }
    [[nodiscard]] std::string likely_drill_map() const;
    void invalidate() { update_ = true; }
    void invalidate_duel_panel()
    {
        update_duel_panel_ = true;
        if (screen_ == Screen::servers) update_ = true;
    }
    bool directory_visible() const;
    void reload_locale();
    void apply_theme();
    void install_menu_header();
    void install_menu_backdrop();
    void update_pause_map_art(Rml::Element& element, const std::string& map);
    std::optional<bool> pending_playlist_tab_;
    bool open_workshop_from_header_{};

    static std::string markup(std::string_view plain);
    static void set_text(Rml::ElementDocument* doc, const char* id, const std::string& rml);
    static bool set_text_if_changed(Rml::Element& element, const std::string& rml);

private:
    void ProcessEvent(Rml::Event&) override;
    void handle_click(Rml::Element* element, Rml::Event* event = nullptr);
    void handle_keydown(Rml::Event& event);
    void handle_input_commit(Rml::Element* element, bool blur_only);

    void update_content();
    [[nodiscard]] std::filesystem::path lobby_data_dir() const;
    static std::string format_score(double value, bool time_based);
    void lobby_load_state();
    void update_home();
    void update_home_standings();
    void update_home_social();
    void set_home_chat_scope(MatchChatScope scope);
    void handle_home_chat_action(Rml::Element& element, std::string_view action);
    void seed_home_chat_capture();
    void set_home_chat_open(bool open, bool user = false);
    void send_home_chat();
    std::string home_drill_card(const av::sim::LobbyDrillEntry& entry, int width);
    std::vector<const av::sim::LobbyDrillEntry*> same_map_drills(const av::sim::LobbyDrillEntry& current);
    void update_more_drills();
    void check_home_empty_shelves();
    void check_home_chromas();
    void check_results_pick();
    void update_home_rooms();
    void update_quick_status(const char* id, bool show = true);
    void join_browser_room(std::string code);
    int update_room_list(const char* list_id, const char* sort_id, const nlohmann::json& rooms);
    void update_home_loadout();
    bool handle_home_action(const std::string& action, Rml::Element* element);
    bool scroll_home_shelf(Rml::Element* target, int step);
    void update_lobby();
    void update_lobby_motion(double now);
    void update_drill_cards(Rml::Element* list);
    void lobby_motion_reset();
    bool dismiss_lobby_overlay();
    void start_lobby_picker_close();
    void request_lobby_scene(std::string id);
    void pump_lobby_scene(double now);
    void show_lobby_scene(std::string id, std::string src, double now);
    void update_lobby_caption(std::string_view id);
    void update_playlists();
    void update_playlist_history(const av::sim::Playlist& playlist);
    void leave_playlist_history();
    bool handle_playlist_action(const std::string& action, Rml::Element* element);
    bool handle_playlist_input(Rml::Element* element, bool commit);
    void handle_playlist_drag(Rml::Event& event);
    void launch_playlist_round();
    void advance_playlist();
    void close_replay();
    void retry_playlist_round();
    void update_playlist_results();
    const av::sim::DrillFile* cached_lobby_drill(const av::sim::LobbyDrillEntry& entry);
    std::string playlist_drill_thumb(const av::sim::LobbyDrillEntry& entry);
    std::string playlist_art(const av::sim::LobbyDrillEntry& entry);
    static void ensure_playlist_elements_registered();
    bool sync_lobby_launch_config(const av::sim::PlaylistItem* row = nullptr);
    bool handle_lobby_action(const std::string& action, Rml::Element* element);
    bool handle_lobby_input(Rml::Element* element, bool commit_or_enter);
    bool handle_lobby_keydown(Rml::Event& event);
    void handle_lobby_search_keydown(Rml::Event& event);
    void select_lobby_result(int step, bool start);
    void initialize_duel_panel();
    void update_duel_panel();
    void change_duel_panel_control(Rml::Element&);
    void update_online();
    void update_host_controls();
    void host_online_room();
    void update_duel_lobby();
    void send_lobby_chat();
    void update_loading();
    void tick_loading_motion();
    void update_servers();
    using MovingNames = std::vector<std::pair<Rml::Element*, NameGradient>>;
    static void collect_moving_names(Rml::Element& list, MovingNames& names);
    static void animate_names(Rml::Element& list, const MovingNames& names);
    MovingNames standings_names_, home_chat_names_;
    void directory_action(const std::string& action, int index = -1);
    void update_settings();
    void layout_theme_cards();
    const av::workshop::WorkshopSession& buddy_session() const;
    void update_collection();
    void seed_collection_capture();
    void back_from_collection();
    bool collection_capture_settled() const;
    void draw_collection_preview(const av::D3D11Renderer&);
    bool handle_collection_preview_event(Rml::Event&);
    void end_collection_drag();
    void update_calibration();
    void update_agent_picker();
    void update_creator();
    void request_workshop();
    void request_workshop_identity();
    void load_workshop_account();
    void ensure_workshop_account();
    void drop_workshop_session();
    void poll_workshop_account();
    void watch_workshop_run(const std::string& code, int place, std::string name, double score);
    void open_drill_page();
    void update_lobby_board(const av::sim::LobbyDrillEntry* entry);
    void update_duel_setups();
    void update_combat_report();
    void update_duel_summary();
    void update_buy_menu();
    void open_import_wizard();
    void open_welcome(bool startup, bool new_player);
    void capture_welcome(StartupImport);
    void open_import_panel();
    void update_welcome();
    void close_import_wizard();
    void update_import_wizard();
    void finish_import();
    void add_import_files(const std::vector<std::filesystem::path>&);
    void handle_import_event(Rml::Event&);
    void hover_buy(Rml::Element* element);
    [[nodiscard]] std::string buy_icon(std::string_view id) const;
    void apply_translations();

    bool handle_settings_action(const std::string& action, Rml::Element* element);
    bool handle_collection_action(const std::string& action, Rml::Element* element);
    bool handle_calibration_action(const std::string& action, Rml::Element* element);
    bool handle_agent_action(const std::string& action, Rml::Element* element);
    bool handle_creator_action(const std::string& action, Rml::Element* element);
    void handle_creator_map(Rml::Event& event);
    void handle_creator_hunter_drag(Rml::Event& event);
    bool handle_duel_setup_action(const std::string&, Rml::Element*, Rml::Event*);
    void load_duel_setups(std::string map);
    void validate_duel_setups();
    bool handle_creator_field(const std::string& field, const std::string& raw);

    void creator_new();
    void creator_load();
    bool creator_save_draft();
    bool creator_backup_before_replace();
    void creator_export();
    void creator_import();
    void creator_import_run();
    void creator_add_bot(std::string_view move);
    void creator_remember_top();
    [[nodiscard]] std::string creator_view_markup();
    [[nodiscard]] std::string creator_items_markup();
    [[nodiscard]] std::string creator_props_markup();
    [[nodiscard]] std::array<double, 4> creator_world_bounds() const;
    void creator_project(double x, double z, double& left, double& top) const;
    void creator_unproject(double left, double top, double& x, double& z) const;
    bool creator_pointer(Rml::Event& event, double& x, double& z) const;
    void layout_creator_map();
    void draw_creator_detailed(const av::D3D11Renderer& renderer);
    bool handle_creator_detailed_event(Rml::Event& event);
    void position_creator_hunter_line();
    [[nodiscard]] double creator_x() const;
    [[nodiscard]] double creator_z() const;

    bool has_asset(std::string_view virtual_path) const;
    bool matches(const Drill&) const;
    void ensure_selection_matches();
    std::string cover(const std::string& id) const;
    std::string t(std::string_view text) const;
    std::string tr(std::string_view text) const;

    Menus& menus_;
    av::RmlContext ui_;
    MenuSelect menu_select_;
    Rml::ElementDocument* document_{};
    Screen screen_{Screen::playing};
    MenuAction action_{MenuAction::none};
    bool update_{true};
    bool updating_replay_seek_{};
    bool updating_vulcan_color_{};
    bool update_duel_panel_{true};
    std::array<std::string, 4> duel_panel_markup_;
    int drill_columns_{4};
    unsigned home_width_{};
    int capture_control_stage_{};
    double capture_control_opened_at_{};
    bool home_active_{true};
    // Expanded until the player collapses it, then collapsed for the rest of the session.
    bool home_chat_expanded_{true};
    bool home_chat_open_{}, home_chat_focus_{}, home_chat_scroll_after_layout_{};
    std::optional<float> home_chat_scroll_;
    MatchChatScope home_chat_scope_{MatchChatScope::global};
    std::array<std::string, 3> home_chat_drafts_;
    ChatHit home_chat_selected_;
    int home_chat_reply_{};
    bool home_chat_resume_input_{}, home_chat_syncing_checkbox_{};
    bool home_chat_people_{}, home_chat_report_confirm_{}, home_chat_capture_seeded_{};
    bool practice_active_{};
    std::string practice_map_;
    std::vector<PracticePose> practice_poses_;
    std::string home_map_; // The map behind Home's Play again button.
    bool home_workshop_failed_{};
    bool home_workshop_loaded_{};
    std::future<nlohmann::json> home_catalog_;
    std::future<std::vector<Menus::HomeStanding>> home_standings_request_, home_avatar_request_;
    std::vector<Menus::HomeStanding> home_standings_;
    std::chrono::steady_clock::time_point home_standings_due_{};
    bool home_standings_loaded_{};
    std::string standings_sort_{"place"};
    bool standings_descending_{};
    std::future<std::vector<Menus::HomeStanding>> standings_avatar_request_;
    std::unordered_map<std::string, std::string> standings_avatars_;
    void update_standings_avatars();
    struct WorkshopCard { std::string code, title, map; bool ranked{}; };
    std::vector<WorkshopCard> home_maps_;
    bool workshop_play_from_home_{};
    std::array<int, 2> home_first_card_{};
    int home_columns_{1};
    std::string error_;
    std::string room_status_;
    bool room_join_feedback_{};
    std::optional<Menus::PlayerMenu> drawn_player_menu_;
    std::filesystem::path data_;

    // Loading motion is decorative and advances on the wall clock.
    // animation, so a long load between presents skips ahead instead of stalling.
    std::chrono::steady_clock::time_point loading_started_at_{};
    std::string loading_destination_;
    bool loading_motion_started_{};
    struct LoadingPlanResult { std::string key, art; unsigned bots{}, starts{}; };
    std::future<LoadingPlanResult> loading_plan_future_;
    std::string loading_plan_key_, loading_plan_attempted_, loading_plan_art_;
    unsigned loading_plan_bots_{}, loading_plan_starts_{};
    std::uint64_t loading_plan_serial_{};

    // S13 Training lobby state
    LobbyPlaylistsHook lobby_playlists_;
    std::vector<av::sim::Playlist> playlists_;
    std::vector<av::sim::DrillHistory::RunSummary> playlist_drill_runs_;
    std::vector<av::sim::DrillHistory::RunSummary> lobby_drill_runs_;
    av::sim::PlaylistHistory playlist_runs_;
    std::string playlist_selected_;
    std::string playlist_run_id_;
    std::string playlist_run_name_;
    std::string playlist_pick_map_;
    bool playlist_editing_{};
    bool playlist_picking_{};
    bool playlist_delete_pending_{};
    int playlist_drag_index_{-1};
    bool playlist_running_{};
    bool playlist_paused_{};
    bool playlist_recorded_{};
    bool playlist_history_open_{};
    float playlist_list_scroll_{};
    float playlist_history_scroll_{};
    std::optional<float> playlist_pending_scroll_;
    bool playlist_restore_scroll_{};
    int playlist_scroll_test_step_{};
    float playlist_scroll_test_list_{};
    float playlist_scroll_test_history_{};
    std::optional<av::sim::PlaylistRun> playlist_summary_;
    bool playlist_auto_{};
    bool playlist_card_hidden_{};
    std::optional<double> playlist_prior_best_;
    std::vector<av::sim::PlaylistItem> playlist_queue_;
    std::vector<av::sim::PlaylistRunItem> playlist_scores_;
    std::size_t playlist_index_{};
    int playlist_round_{};
    std::chrono::steady_clock::time_point playlist_started_;
    std::chrono::steady_clock::time_point playlist_deadline_;
    std::chrono::steady_clock::time_point replay_opened_;
    bool replay_capture_checked_{};
    av::sim::LobbyPicks lobby_picks_;
    av::sim::HoursPlayed lobby_hours_;
    av::sim::DrillTweaksMap lobby_tweaks_;
    av::sim::AimRushMap lobby_aim_rush_;
    av::sim::DrillLoadoutMap lobby_loadouts_;
    av::sim::EnemyRankMap lobby_ranks_;
    std::string lobby_menu_;        // "", "map", "sort", "gun"
    std::string lobby_search_;
    bool lobby_reveal_selection_{};
    bool lobby_full_map_{};
    bool lobby_stats_open_{};
    bool lobby_duels_open_{true};
    bool lobby_renaming_{};
    bool lobby_state_loaded_{};
    bool lobby_picker_on_show_{};
    bool lobby_update_runs_cache_{true};
    std::vector<av::sim::LobbyDrillEntry> lobby_entries_;
    std::map<std::string, av::sim::LobbyDrillEntry> lobby_by_code_;
    std::vector<av::sim::LobbyDrillGroup> lobby_groups_;
    std::unordered_map<std::string, av::sim::DrillFile> lobby_scene_cache_;
    std::vector<av::sim::DrillHistory::RunSummary> lobby_capture_runs_;

    // Home map picker motion, crossfade and asynchronous scene preparation.
    struct LobbySceneLoad {
        std::string id;
        std::string src;
        std::uint64_t request{};
    };
    lobby_motion::Intro lobby_intro_;
    lobby_motion::Eased lobby_caption_;
    lobby_motion::Eased lobby_scene_fade_;
    lobby_motion::Eased lobby_stats_fade_;
    lobby_motion::Eased lobby_stats_panel_;
    lobby_motion::Eased lobby_chevron_;
    lobby_motion::Eased lobby_duels_slide_;
    lobby_motion::Eased lobby_nav_fade_;
    std::vector<lobby_motion::Eased> lobby_band_weights_;
    std::vector<std::string> lobby_band_labels_;
    lobby_motion::RequestGate lobby_scene_gate_;
    lobby_motion::SceneQueue lobby_scene_queue_;
    std::future<LobbySceneLoad> lobby_scene_future_;
    std::string lobby_scene_shown_;
    std::string lobby_scene_next_id_;
    std::string lobby_scene_next_src_;
    std::string lobby_committed_scene_id_{"all"};
    double lobby_motion_now_{};
    double lobby_picker_opened_{};
    bool lobby_picker_visible_{};
    bool lobby_picker_closing_{};
    bool lobby_nav_fade_pending_{};
    bool lobby_motion_enabled_{true};

    I18nCatalog i18n_;
    CollectionCatalog catalog_;
    nlohmann::json skin_clips_;
    double fov_{103.0};
    bool reflex_available_{true};
    bool amd_anti_lag_available_{};

    // Sensitivity tools & numeric inline-edit state
    std::string num_edit_field_;
    std::optional<std::string> num_edit_text_;
    bool tracer_controls_open_{};
    bool suppress_blur_commit_{};
    double sens_other_value_{1.2};
    std::string sens_other_game_{"cs2"};
    std::string sens_status_;
    std::string sens_edit_target_;
    // Settings page motion and per-category scroll (screen_settings.cpp)
    bool openvaim_import_open_{};
    std::optional<MigrationPreview> openvaim_preview_;
    std::string openvaim_status_;
    int settings_scroll_tab_{};
    std::array<float, 8> settings_scroll_{};
    std::array<std::string, 2> chat_word_drafts_;
    bool chat_reset_confirm_{};
    const Theme* theme_{};
    // Scroll to apply after the next layout, when a rebuild changes the content height.
    float pending_scroll_{-1.0f};
    std::optional<bool> pending_theme_focus_;

    // Crosshair editor state
    std::string xh_scope_{"primary"};
    bool xh_err_preview_{};
    bool xh_local_loaded_{};
    int xh_local_choice_{-1};
    LocalCrosshairProfiles xh_local_profiles_;
    CrosshairUndo xh_undo_;
    bool xh_pro_open_{};
    std::string xh_search_, xh_code_, xh_status_, xh_pro_status_;
    struct CrosshairBackground {
        std::string id, name, asset;
        bool first_person{};
    };
    std::vector<CrosshairBackground> xh_backgrounds_;
    void apply_crosshair(nlohmann::json);
    bool close_crosshair_picker();

    // VALORANT import wizard (screen_import.cpp)
    enum class WelcomeStep { news, online, tips, settings };
    struct ImportWizard {
        std::vector<WelcomeStep> steps;
        std::size_t step{};
        std::string news_version;
        std::vector<std::string> news;
        std::vector<std::string> news_images;
        // Side the next step enters from. Cleared once drawn, so a rebuild does not replay it.
        std::string_view enter;
        // Focus the way forward after the footer is rebuilt: 1 quietly, 2 with the keyboard ring.
        int focus_next{1};
        Rml::ElementDocument* document{};
        std::vector<std::filesystem::path> files;
        std::vector<ValorantAccountFiles> accounts;
        std::optional<ImportPreview> preview;
        std::string status;
        // Status text already on screen, so its reveal does not replay on rebuilds.
        std::string status_shown;
        bool help_open{true};
        bool details_open{};
        bool dirty{};
        bool closing{};
    };
    ImportWizard import_;
    bool import_startup_done_{};

    // Collection & Agent Picker state
    std::string collection_tab_{"vandal"};
    std::shared_ptr<CollectionPreviewLoader> collection_preview_loader_;
    std::string collection_preview_id_;
    std::string collection_buddy_weapon_{"vandal"};
    int agent_focus_{};

    // Creator state. The draft is the upstream drill object (schema from
    // app/studio/drill.js); the map is the packed minimap for game maps.
    av::sim::StudioDrill creator_;
    CreatorMap creator_map_;
    std::string creator_status_;
    std::future<void> creator_download_;
    std::future<nlohmann::json> workshop_edit_;
    nlohmann::json creator_workshop_ = nlohmann::json::object();
    std::string workshop_edit_token_, workshop_updating_;
    bool workshop_edit_stale_{};
    struct CoachDownload {
        std::string coach;
        std::vector<std::string> codes;
        std::filesystem::path folder, profile;
    };
    std::optional<CoachDownload> coach_download_;
    std::future<WorkshopOrigin> workshop_play_;
    struct WorkshopScoreSubmission {
        std::future<nlohmann::json> response;
        std::chrono::steady_clock::time_point started;
        std::string token, account, code;
        std::uint64_t generation;
        std::shared_ptr<const av::client::DrillRecording> recording;
    };
    struct WorkshopScoreCache {
        nlohmann::json response;
        std::chrono::steady_clock::time_point started;
        std::string token, account, code;
    };
    std::vector<WorkshopScoreSubmission> workshop_submissions_;
    std::vector<std::future<void>> workshop_uploads_;
    std::optional<WorkshopScoreCache> workshop_score_cache_;
    std::uint64_t workshop_score_generation_{};
    bool workshop_play_stale_{};
    std::string workshop_play_token_;
    std::string workshop_play_code_;
    bool workshop_open_{};
    bool workshop_publish_confirm_{};
    bool workshop_publish_stale_{};
    std::string workshop_publish_token_, workshop_publish_account_, workshop_publish_status_;
    nlohmann::json workshop_publish_draft_;
    std::future<std::string> workshop_publish_;
    void clear_workshop_publish() {
        workshop_publish_confirm_ = false;
        workshop_publish_stale_ = true;
        workshop_publish_draft_ = nullptr;
        workshop_publish_token_.clear();
        workshop_publish_account_.clear();
    }
    bool workshop_stale_{};
    av::workshop::CatalogSort workshop_sort_ = av::workshop::CatalogSort::newest;
    bool workshop_ranked_{};
    int workshop_page_{1};
    int workshop_total_{};
    int workshop_page_size_{1};
    std::future<nlohmann::json> workshop_catalog_;
    std::future<av::workshop::WorkshopSession> workshop_sign_in_;
    bool workshop_sign_in_stale_{};
    bool header_signed_in_{};
    std::optional<av::workshop::WorkshopSession> workshop_session_;
    std::future<std::pair<std::string, nlohmann::json>> workshop_identity_;
    bool workshop_identity_stale_{};
    std::future<void> workshop_logout_;
    std::future<std::pair<std::string, bool>> workshop_like_;
    bool workshop_like_stale_{};
    std::string workshop_account_status_;
    bool workshop_scores_open_{};
    unsigned workshop_scores_generation_{};
    std::uint64_t workshop_scores_identity_generation_{};
    std::string workshop_scores_pending_;
    std::string workshop_scores_code_;
    std::vector<std::pair<unsigned, std::future<nlohmann::json>>> workshop_scores_;
    // Drills page leaderboard. One request at a time. The open board reloads every 10 seconds.
    struct LobbyBoard { nlohmann::json scores; std::string token; std::chrono::steady_clock::time_point at{std::chrono::steady_clock::now()}; };
    std::map<std::string, LobbyBoard> lobby_boards_;
    std::future<nlohmann::json> lobby_board_request_;
    std::string lobby_board_pending_, lobby_board_token_, lobby_board_code_;
    std::string lobby_board_note_, lobby_board_status_;
    bool lobby_board_full_{};
    std::chrono::steady_clock::time_point lobby_board_due_{std::chrono::steady_clock::time_point::max()};
    std::optional<std::filesystem::path> workshop_account_dir_;
    bool workshop_account_tried_{};
    struct WorkshopRun { std::string code; bool ranked{}; };
    std::optional<WorkshopRun> workshop_run_;
    bool creator_loaded_{};
    bool creator_export_ok_{};
    bool creator_detailed_{};
    std::shared_ptr<CreatorDetailed> creator_detail_scene_;
    av::sim::StudioLevels creator_detail_levels_;
    std::string creator_detail_place_;
    std::array<double, 3> creator_orbit_target_{};
    double creator_orbit_yaw_{}, creator_orbit_pitch_{0.6981317008}, creator_orbit_distance_{26};
    double creator_drag_x_{}, creator_drag_y_{};
    double creator_camera_travel_{};
    int creator_camera_drag_{-1};
    unsigned creator_fly_keys_{};
    std::chrono::steady_clock::time_point creator_fly_last_{};
    std::string creator_place_loaded_;
    int creator_selected_{-1};
    std::vector<std::filesystem::path> creator_run_files_;
    bool creator_hunter_dragging_{};
    av::sim::ScenePoint2 creator_hunter_drag_from_{};
    std::array<av::sim::ScenePoint, 2> creator_hunter_drag_line_{};
    double creator_cursor_x_{0.0}, creator_cursor_y_{0.0};
    bool creator_cursor_top_{};
    double creator_cursor_z_{-2.0};
    CreatorMap duel_map_;
    const Theme* duel_map_theme_ = nullptr;
    std::optional<av::sim::CollisionWorld> duel_collision_;
    nlohmann::json duel_drafts_, duel_approved_;
    std::unordered_map<std::string, std::string> duel_rejected_reasons_;
    std::string duel_map_id_;
    std::size_t duel_selected_{};
    bool duel_defender_{};
    std::optional<BuyState> buy_menu_drawn_;
    std::string buy_hover_;
    BuyHoverSound buy_sound_;
    std::array<unsigned, 2> buy_size_{};
    unsigned buy_open_seen_{};
    std::string buy_clicked_;
    std::shared_ptr<CalibrationRuntime> calibration_;
};

}
