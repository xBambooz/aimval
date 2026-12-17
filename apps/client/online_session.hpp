#pragma once

#include "client.hpp"
#include "drill_session.hpp"
#include "duel_announcer.hpp"
#include "killfeed.hpp"
#include "duel_scoreboard.hpp"
#include "scoreboard.hpp"
#include "av/input/raw_input.hpp"
#include "av/net/client.hpp"
#include "av/net/duels.hpp"
#include "av/net/smokes.hpp"
#include "av/net/udp_socket.hpp"
#include "viewmodel/procedural.hpp"

#include <algorithm>
#include <bitset>
#include <future>
#include <map>
#include <set>
#include <utility>

namespace aimval {

struct LocalDuel;
class QuickPeer;

struct RoomConnection {
    std::string code, map, mode, weapon;
    av::net::RoomToken token;
    av::net::UdpEndpoint server;
    std::shared_ptr<av::net::MovementMap> terrain;
    std::shared_ptr<LocalDuel> local;
    std::string ticket;
    bool bot{};
    std::wstring lobby;
    std::shared_ptr<QuickPeer> quick_peer;
    std::string bot_rank;
    bool this_pc{};
};

class QuickPeer {
public:
    QuickPeer();
    ~QuickPeer();
    QuickPeer(const QuickPeer&) = delete;
    QuickPeer& operator=(const QuickPeer&) = delete;

    static constexpr std::size_t maxPacketBytes = 2048;
    static constexpr std::size_t maxQueueDepth = 256;
    static constexpr std::size_t maxPacketsPerSecond = 512;

    [[nodiscard]] bool send_packet(std::string_view bytes);
    [[nodiscard]] bool send_token(const av::net::RoomToken& token);
    void drain_packets(std::vector<std::string>& out);
    [[nodiscard]] std::optional<av::net::RoomToken> take_guest_token();
    [[nodiscard]] bool is_open() const;
    [[nodiscard]] bool is_closed() const;
    [[nodiscard]] std::size_t dropped_packets() const;
    [[nodiscard]] std::uint32_t child_process_id() const;
    void close();

    struct Impl;
private:
    friend class QuickHostSession;
    std::unique_ptr<Impl> impl_;
};

class QuickHostSession {
public:
    enum class Role { host, guest };
    enum class State { idle, hosting, joining, connecting, connected, failed, closed };

    QuickHostSession();
    ~QuickHostSession();
    QuickHostSession(const QuickHostSession&) = delete;
    QuickHostSession& operator=(const QuickHostSession&) = delete;

    void start_host(const std::filesystem::path& root, RoomRequest request,
                    std::string name, int color, std::wstring_view lobby_override,
                    bool relay_only = false, bool as_guest = false);
    void start_join(const std::filesystem::path& root, std::string invite,
                    std::string name, int color, std::wstring_view lobby_override,
                    bool relay_only = false, bool as_guest = false);
    void poll();
    void cancel();

    [[nodiscard]] State state() const;
    [[nodiscard]] Role role() const;
    [[nodiscard]] bool relay_only() const;
    [[nodiscard]] const std::string& invite() const;
    [[nodiscard]] std::string invite_link() const;
    [[nodiscard]] const std::string& status_text() const;
    [[nodiscard]] const std::string& error() const;
    [[nodiscard]] const std::string& map() const;
    [[nodiscard]] const std::string& weapon() const;
    [[nodiscard]] const std::string& opponent_name() const;
    [[nodiscard]] int opponent_color() const;
    [[nodiscard]] bool ready_to_connect() const;
    [[nodiscard]] RoomConnection take_connection();

    struct Impl;
private:
    std::unique_ptr<Impl> impl_;
};

// Rollout availability from the lobby: available, relay, guest, signInRequired. Null when unreachable.
[[nodiscard]] nlohmann::json quick_host_capabilities(const std::filesystem::path& root,
                                                     std::wstring_view lobby_override);
[[nodiscard]] bool valid_quick_invite(std::string_view value);
[[nodiscard]] std::string parse_quick_invite(std::string_view value);
[[nodiscard]] RoomConnection connect_quick_local_duel(
    const std::filesystem::path& root, std::string map, std::string weapon,
    std::shared_ptr<QuickPeer> peer, av::net::RoomToken& guest_token_out,
    std::shared_ptr<av::net::MovementMap> terrain = {},
    std::optional<std::uint32_t> seed = std::nullopt);

[[nodiscard]] nlohmann::json duel_lobby_request(const std::filesystem::path& root,
                                                const nlohmann::json& command,
                                                std::wstring_view lobby_override);
[[nodiscard]] RoomConnection connect_room(const std::filesystem::path& root, RoomRequest request,
                                          std::wstring_view lobby_override);
[[nodiscard]] bool valid_room_loadout(std::string_view weapon);
[[nodiscard]] RoomConnection connect_local_duel(const std::filesystem::path& root,
    RoomRequest request, std::shared_ptr<av::net::MovementMap> terrain = {},
    std::optional<std::uint32_t> seed = std::nullopt,
    av::net::LoadDuelMap load_map = {});
[[nodiscard]] RoomConnection renew_room_token(const std::filesystem::path& root,
                                              RoomConnection connection,
                                              std::wstring_view lobby_override);
[[nodiscard]] std::shared_ptr<av::net::MovementMap> load_online_terrain(
    const std::filesystem::path& root, std::string_view map);

class OnlineSession {
public:
    OnlineSession(RoomConnection connection, const std::filesystem::path& root);
    ~OnlineSession();

    bool step(const av::InputSample&, const PlayerSettings&, const Settings&, double elapsed,
              const std::optional<av::net::ShotView>& displayed, bool active,
              DrillAudio* audio = nullptr);
    // Dev aid (--auto-walk): a held move direction that replaces the bound keys.
    void set_auto_move(int forward, int strafe) { auto_move_ = {forward, strafe}; }
    // Capture aid: held buttons applied while --auto-walk moves.
    void set_auto_buttons(std::uint32_t buttons) { auto_buttons_ = buttons; }
    void set_view_angles(double yaw, double pitch);
    [[nodiscard]] double alpha() const { return std::clamp(ticks_.alpha(), 0.0, 1.0); }
    [[nodiscard]] av::MapCamera camera(double fov) const;
    [[nodiscard]] av::MapCamera camera(double fov, double alpha) const;
    // The local pawn at the same interpolated state the camera uses (feet, eye, crouch).
    [[nodiscard]] av::sim::MovementPose render_pose(double alpha) const;
    [[nodiscard]] av::ViewmodelInput weapon_view() const;
    [[nodiscard]] av::ViewmodelInput weapon_view(double alpha) const;
    [[nodiscard]] std::optional<av::net::RemoteView> remote_view() const;
    // The opponent's hand grip on a map rope, when the latest snapshot has them attached.
    [[nodiscard]] std::optional<av::sim::Vec3> rope_grip() const;
    [[nodiscard]] SessionPresentation presentation(
        const av::MapCamera&, const std::optional<av::net::RemoteView>&) const;
    [[nodiscard]] double seconds() const { return tick_ * av::sim::tick_seconds; }
    // Session time at render `alpha`, matching the camera interpolation (seconds() steps per tick).
    [[nodiscard]] double render_seconds(double alpha) const
    {
        return (static_cast<double>(tick_) - 1 + std::clamp(alpha, 0.0, 1.0)) * av::sim::tick_seconds;
    }
    [[nodiscard]] std::string status() const;
    [[nodiscard]] const av::net::Client& client() const { return client_; }
    void select_agent(av::sim::AgentId);
    [[nodiscard]] std::uint8_t allowed_agents() const { return client_.kits().mask; }
    [[nodiscard]] bool abilities_enabled() const { return allowed_agents() != 0; }
    [[nodiscard]] bool force_default_model() const { return client_.kits().forceDefault; }
    [[nodiscard]] av::sim::AgentId selected_agent() const { return client_.kits().selected; }
    [[nodiscard]] const av::sim::AbilityView& ability_view(bool opponent = false) const
    {
        return client_.kits().seats[client_.seat() ^ static_cast<unsigned>(opponent)];
    }
    [[nodiscard]] av::sim::AgentId agent(bool opponent = false) const { return ability_view(opponent).agent; }
    void arena_choice(av::net::ArenaChoice choice, std::uint64_t target = 0);
    [[nodiscard]] const av::net::SmokeTable& smoke_table() const { return smoke_table_; }
    [[nodiscard]] const av::sim::MovementRules& rules() const { return rules_; }
    [[nodiscard]] const std::string& mode() const { return connection_.mode; }
    [[nodiscard]] const std::string& map() const { return connection_.map; }
    [[nodiscard]] const std::string& code() const { return connection_.code; }
    // Duel progress for Discord: phase and score (own, other) from the latest snapshot.
    [[nodiscard]] std::optional<av::net::DuelState> duel_state() const { return client_.latest().duel; }
    [[nodiscard]] std::string opponent_label() const
    {
        if (connection_.bot || connection_.local) return killfeed::duel_bot_name(connection_.bot_rank);
        return opponent_name_;
    }
    [[nodiscard]] const std::string& weapon() const { return loadout_.weapon().id; }
    [[nodiscard]] std::string_view start_weapon() const { return loadout_.start_weapon(); }
    [[nodiscard]] std::string_view slot_weapon(int slot) const;
    [[nodiscard]] std::string_view remote_start_weapon() const { return remote_primary_weapon_; }
    [[nodiscard]] std::string_view remote_slot_weapon(int slot) const;
    [[nodiscard]] double weapon_reload_seconds(std::string_view id) const;
    [[nodiscard]] double weapon_equip_seconds(int slot, std::string_view id) const;
    void set_opponent_name(std::string name) { opponent_name_ = std::move(name); }
    void set_own_name(std::string name) { own_name_ = std::move(name); }
    [[nodiscard]] std::string own_label() const { return own_name_.empty() ? "Player" : own_name_; }
    [[nodiscard]] auto duel_scoreboard() const { return duel_scoreboard_stats(scoreboard_results_); }
    [[nodiscard]] bool pvp_mode() const { return connection_.mode == "pvp"; }
    [[nodiscard]] const std::array<ScoreboardStats, 2>& pvp_scoreboard() const { return pvp_stats_; }
    [[nodiscard]] ScoreboardHud scoreboard_hud(int own_color, int enemy_color) const;
    struct ReplicatedAbilityState {
        av::sim::AbilityState state{};
        av::sim::AbilityView view{};
        std::vector<av::sim::AbilityEvent> events;
        bool shot{false};
        bool alternate{false};
        unsigned pellets{1};
    };
    void set_replicated_ability(std::size_t seat, ReplicatedAbilityState ability);
    [[nodiscard]] std::optional<double> opponent_death_age() const;
    [[nodiscard]] const std::optional<av::net::KillEvent>& death_kill() const { return death_kill_; }
    [[nodiscard]] std::string skin_key(int slot) const;
    [[nodiscard]] std::string viewmodel_weapon(int slot) const;
    void set_skins(av::net::SlotSkins skins)
    {
        skins[av::net::playerModelSlot] = model_;
        tracer_skins_ = skins;
        client_.set_skins(std::move(skins));
    }
    // The player model other players see (empty for the default agent). The server keeps it only
    // for a player it allows.
    void set_model(std::string model)
    {
        if (model == model_) return;
        model_ = std::move(model);
        set_skins(tracer_skins_);
    }
    void set_inspect_clips(std::array<bool, 3> clips) { inspect_clips_ = clips; }
    [[nodiscard]] int active_slot() const { return loadout_.active(); }
    [[nodiscard]] int magazine() const { return gun_.magazine; }
    [[nodiscard]] int reserve() const { return loadout_.weapon().reserveAmmo; }
    [[nodiscard]] bool preview() const { return bool(connection_.local) && !connection_.quick_peer && !connection_.this_pc; }
    [[nodiscard]] bool minimap_enemy_visible() const { return enemy_visible_on_minimap_; }
    [[nodiscard]] std::optional<av::sim::DuelSessionSummary> take_summary()
    {
        return std::exchange(summary_, std::nullopt);
    }
    [[nodiscard]] bool handles_disconnect() const { return !connection_.ticket.empty(); }
    void finish_match(bool leave_party);
    void poll_history(const std::filesystem::path& profile);
    [[nodiscard]] bool has_staged_map() const { return staged_map_.has_value(); }
    [[nodiscard]] const std::shared_ptr<av::net::MovementMap>& terrain() const
    {
        return connection_.terrain;
    }
    [[nodiscard]] const av::sim::MapDoors& map_doors() const noexcept { return map_doors_; }
    [[nodiscard]] const av::sim::ProjectileWorld* camera_world() const
    {
        return connection_.terrain ? &connection_.terrain->projectiles : nullptr;
    }
    [[nodiscard]] std::array<float, 3> local_feet() const
    {
        const auto feet = client_.local_pose();
        return {static_cast<float>(feet.x), static_cast<float>(feet.y), static_cast<float>(feet.z)};
    }
    [[nodiscard]] bool is_death_paused() const { return paused_death_tick_.has_value(); }
    void stage_map(std::uint32_t loadId, std::string map,
                   std::shared_ptr<av::net::MovementMap> terrain);
    void fail_map_load(std::uint32_t load_id);
    [[nodiscard]] bool host() const
    {
        const auto& duel = client_.latest().duel;
        return !client_.in_arena() && duel && duel->slot == 0;
    }
    [[nodiscard]] bool paused() const
    {
        const auto& duel = client_.latest().duel;
        return duel && duel->paused;
    }
    void request_map(std::string_view map)
    {
        client_.request_map(map);
        queued_map_.assign(map);
    }
    void pause() { client_.duel_control(av::net::DuelControl::pause); }
    void resume() { client_.duel_control(av::net::DuelControl::resume); }
    void end_session() { client_.duel_control(av::net::DuelControl::endSession); }
    void skip_scene() { client_.duel_control(av::net::DuelControl::skip); }
    void flag_scene(av::net::DuelFlagReason reason);
    // A Duel is loaded and the local player is alive.
    [[nodiscard]] bool can_buy() const
    {
        const auto& duel = client_.latest().duel;
        const auto& held = client_.predicted().weapon;
        return !client_.watching() && duel && av::net::duel_buy_phase(duel->phase) && !(held.slot && !held.health);
    }
    void buy_weapon(std::string_view weapon) { client_.buy_weapon(weapon); }
    void buy_armor(std::string_view kind)
    {
        client_.buy_armor(kind);
        bought_armor_ = kind;
    }
    [[nodiscard]] const std::string& bought_armor() const { return bought_armor_; }

private:
    std::string bought_armor_;
    void reconcile_weapon(const av::net::Snapshot&, const av::net::PlayerState&);
    av::net::PlayerState predict(av::net::PlayerState, const av::sim::PlayerInput&);
    void combat_feedback(DrillAudio*);
    void reset_map_doors();
    void sync_map_doors();
    void round_audio(DrillAudio&, const av::net::Snapshot&);
    void sync_duel(const std::optional<av::net::DuelState>& duel);
    void record_result(const av::net::DuelResult&, std::size_t seat);
    RoomConnection connection_;
    av::sim::MapDoors map_doors_;
    std::optional<av::sim::CollisionWorld> door_collision_;
    std::filesystem::path root_;
    struct StagedMap {
        std::uint32_t load_id;
        std::string name;
        std::shared_ptr<av::net::MovementMap> terrain;
    };
    std::optional<StagedMap> staged_map_;
    av::sim::MovementRules rules_;
    av::sim::WeaponRules weapons_;
    av::net::PlayerLoadoutRules loadout_rules_;
    av::net::SmokeTable smoke_table_;
    std::map<std::string, double, std::less<>> loadout_armor_;
    av::net::CombatLoadout loadout_;
    std::string remote_primary_weapon_{"vandal"};
    struct WeaponPrediction {
        av::net::Tick tick;
        av::net::CombatLoadout loadout;
    };
    std::array<std::optional<WeaponPrediction>, av::net::maxMoveLead> weapon_history_;
    std::uint32_t weapon_generation_{};
    struct PendingArenaChoice {
        av::net::ArenaChoice choice;
        std::uint64_t target;
        std::uint32_t generation;
        av::net::Tick sent;
        unsigned retries{};
    };
    std::optional<PendingArenaChoice> pending_choice_;
    bool scene_equip_{}; // A new scene put another weapon in hand, so its equip plays.
    std::optional<av::sim::WeaponShot> predicted_shot_;
    std::uint32_t predicted_shot_id_{};
    std::array<std::uint32_t, av::net::effectLifetime * 2> predicted_ids_{};
    std::array<std::uint32_t, av::net::effectLifetime * 2> enemy_audio_ids_{};
    av::sim::WeaponState gun_;
    av::sim::WeaponState previous_gun_;
    av::sim::PlayerState previous_movement_;
    av::vm::AimSway aim_spring_;
    av::vm::LandingCameraShake land_shake_;
    av::vm::HitRollShake hit_roll_;
    // The active tag arrived with a snapshot before its HitEvent did; that event must not re-arm
    // a tagged landing shake already played for the same tag.
    bool tag_active_{};
    bool tag_event_pending_{};
    std::optional<double> last_spring_yaw_, last_spring_pitch_;
    std::array<int, 2> auto_move_{};
    std::uint32_t auto_buttons_{};
    DrillShotEffects shot_effects_;
    ShotErrorGraph shot_errors_;
    av::net::SlotSkins tracer_skins_;
    std::string model_;
    std::array<bool, 3> inspect_clips_{};
    CombatParticipantReport combat_participant_;
    std::optional<av::net::KillEvent> death_kill_;
    std::array<std::optional<av::net::Tick>, 2> dead_since_;
    std::optional<av::net::Tick> reveal_tick_;
    bool scene_fade_hold_{};
    av::net::Tick combat_life_ended_{};
    std::uint64_t combat_opponent_{};
    std::uint32_t combat_generation_{};
    std::optional<av::net::Tick> paused_death_tick_;
    std::optional<av::net::DuelFlagReason> pending_flag_;
    std::pair<std::uint32_t, std::uint32_t> pending_flag_scene_;
    std::string flag_notice_;
    av::net::Tick flag_notice_until_ = 0;
    std::string opponent_name_, own_name_;
    std::vector<DrillKillEvent> kills_;
    // Duel killfeed: rows plus the wall holes and last hit per shot that decide the wallbang icon.
    struct ShotHoles {
        std::uint32_t shot{};
        std::vector<killfeed::Point> points;
    };
    struct LastHit {
        std::uint32_t shot{};
        killfeed::Point origin{}, point{};
    };
    void note_kill(const av::net::KillEvent&, std::size_t seat);
    std::vector<KillFeedEntry> killfeed_;
    std::array<ShotHoles, 8> shot_holes_;
    std::array<std::optional<LastHit>, 2> last_hit_;
    double confirmed_hit_until_{};
    double last_slot_change_seconds_{0.0};
    std::optional<double> inspect_start_;
    std::array<std::string, 3> slot_keys_{"1", "2", "3"};
    unsigned kill_streak_{};
    std::uint32_t hit_audio_shot_{};
    bool hit_audio_head_{};
    std::uint32_t audio_generation_{};
    // Scene smoke form tick per scene slot, so each smoke sounds once; reset per round.
    std::array<std::uint32_t, av::net::maxSceneSmokes> scene_smoke_form_{};
    std::uint32_t scene_smoke_round_{};
    std::optional<av::net::Tick> countdown_second_;
    bool fight_cue_played_{}, result_cue_played_{};
    DuelAnnouncer announcer_;
    std::uint64_t shots_{};
    std::optional<av::net::UdpSocket> socket_;
    av::net::Client client_;
    enum class DuelSync { playing, reconnecting, admitting, finishing, completed, expired };
    DuelSync duel_sync_{DuelSync::playing};
    std::future<nlohmann::json> duel_request_;
    std::chrono::steady_clock::time_point next_duel_request_{}, reconnect_deadline_{};
    unsigned duel_retries_{};
    bool requested_leave_{};
    bool finish_for_leave_{};
    av::sim::TickAccumulator ticks_;
    av::net::Tick tick_{};
    av::ViewAngles view_;
    std::bitset<257> held_;
    std::optional<std::uint32_t> round_;
    av::net::SightTracker sight_tracker_;
    bool enemy_visible_on_minimap_{false};
    bool enemy_death_minimap_latched_{false};
    bool enemy_death_minimap_visible_{false};
    av::sim::Vec3 round_spawn_{};
    av::net::Tick round_start_tick_{0};
    std::future<std::vector<std::uint32_t>> history_write_;
    std::chrono::steady_clock::time_point next_history_write_{};
    std::map<std::uint32_t, av::sim::DuelSceneRecord> scene_results_;
    std::map<std::uint32_t, av::net::DuelResult> scoreboard_results_;
    std::array<ScoreboardStats, 2> pvp_stats_{};
    std::set<std::uint32_t> pending_history_;
    std::string session_;
    std::optional<av::sim::DuelSessionSummary> summary_;
    bool summary_attempted_{};
    std::uint32_t result_cursor_{}, server_scene_count_{};
    std::optional<std::pair<std::uint32_t, std::uint32_t>> pending_map_outcome_;
    av::net::Tick map_failure_until_{};
    std::string queued_map_;
    struct SlotRequest {
        int slot;
        std::optional<av::net::Tick> first_sent;
    };
    std::optional<SlotRequest> desired_slot_;
    int desired_zoom_{};
    double scope_opened_at_{-1e9};
    std::uint32_t swaps_{};
    // Melee inspect event start in tick seconds; -1 when nothing is being inspected.
    double melee_inspect_start_{-1};
    bool melee_inspect_queued_ = false;
    bool jump_{}, click_{}, reload_{}, alternate_{}, walk_held_{}, crouch_held_{};
    // Ordered look for one step(): motion with the zoom it arrived under, and fire presses.
    struct LookStep {
        std::int64_t dx;
        std::int64_t dy;
        int zoom;
        bool click;
    };
    std::vector<LookStep> look_steps_;
    // Yaw and pitch in degrees at the fire press that set click_.
    std::optional<std::pair<double, double>> click_view_;
    bool crouch_last_pressed_{}, crouch_toggled_{};
    bool kayo_arms_{true};
    float capture_fire_seconds_{-1.f};
    float capture_reload_seconds_{-1.f};
    float capture_ads_{0.f};
    std::array<ReplicatedAbilityState, av::net::roomCapacity> replicated_abilities_{};
};

}
