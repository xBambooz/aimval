#pragma once

#include "av/core/player_name.hpp"

#include "client.hpp"
#include "map_load_identity.hpp"
#include "drill_session.hpp"
#include "av/core/tour_de_force_presentation.hpp"
#include "duel_announcer.hpp"
#include "hush_hud.hpp"
#include "snapshot_sight_smokes.hpp"
#include "killfeed.hpp"
#include "match_title.hpp"
#include "opponent_found.hpp"
#include "duel_scoreboard.hpp"
#include "scoreboard.hpp"
#include "av/input/raw_input.hpp"
#include "av/net/client.hpp"
#include "av/net/client_types.hpp"
#include "av/net/deathmatch_phase.hpp"
#include "av/net/smokes.hpp"
#include "av/net/udp_socket.hpp"
#include "viewmodel/procedural.hpp"

#include <algorithm>
#include <bitset>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <utility>

namespace aimval {

struct RoomConnection {
    std::string code, map, mode, weapon;
    av::net::RoomToken token;
    av::net::UdpEndpoint server;
    std::shared_ptr<av::net::MovementMap> terrain;
    std::string ticket;
    bool bot{};
    std::wstring lobby;
    std::string bot_rank;
    bool this_pc{};
    std::string server_agent;
};

// Hosting from this PC is only in the AimVal download, so every attempt fails with that message.
class QuickHostSession {
public:
    enum class Role { host, guest };
    enum class State { idle, hosting, joining, connecting, connected, failed, closed };

    void start_host(const std::filesystem::path&, RoomRequest, std::string, int, std::wstring_view,
                    bool = false, bool = false, bool = false, bool = false, std::size_t = 0)
    {
        state_ = State::failed;
    }
    void start_join(const std::filesystem::path&, std::string, std::string, int, std::wstring_view,
                    bool = false, bool = false, bool = false)
    {
        role_ = Role::guest;
        state_ = State::failed;
    }
    void poll() {}
    void cancel() { state_ = State::closed; }
    [[nodiscard]] State state() const { return state_; }
    [[nodiscard]] Role role() const { return role_; }
    [[nodiscard]] const std::string& invite() const { return empty_; }
    [[nodiscard]] std::string invite_link() const { return {}; }
    [[nodiscard]] const std::string& status_text() const { return empty_; }
    [[nodiscard]] const std::string& error() const { return error_; }
    [[nodiscard]] const std::string& opponent_name() const { return empty_; }
    [[nodiscard]] int opponent_color() const { return 1; }
    [[nodiscard]] bool arena() const { return false; }
    [[nodiscard]] bool ready_to_connect() const { return false; }
    [[nodiscard]] RoomConnection take_connection() { throw std::runtime_error(error_); }

private:
    State state_ = State::idle;
    Role role_ = Role::host;
    std::string empty_, error_ = "Hosting on this PC needs the AimVal download";
};

[[nodiscard]] inline nlohmann::json quick_host_capabilities(const std::filesystem::path&,
                                                            std::wstring_view)
{
    return {{"available", false}};
}
[[nodiscard]] inline bool valid_quick_invite(std::string_view) { return false; }

[[nodiscard]] nlohmann::json duel_lobby_request(const std::filesystem::path& root,
                                                const nlohmann::json& command,
                                                std::wstring_view lobby_override);
[[nodiscard]] RoomConnection connect_room(const std::filesystem::path& root, RoomRequest request,
                                          std::wstring_view lobby_override);
[[nodiscard]] bool valid_room_loadout(std::string_view weapon);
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
              DrillAudio* audio = nullptr,
              const DisplayedDuelTarget* displayed_target = nullptr);
    void set_roster_jump(bool jump) { roster_jump_ = jump; }
    void note_arena_activity() { arena_activity_ = client_.in_arena(); }
    void note_range_activity(const av::InputSample&, const PlayerSettings&);
    void set_observed_handedness(bool left_handed) { observed_left_handed_ = left_handed; }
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
    [[nodiscard]] MatchTitle match_title() const;
    [[nodiscard]] const av::net::Client& client() const { return client_; }
    void set_turn_locomotion(const av::agents::Locomotion* locomotion) { client_.set_turn_locomotion(locomotion); }
    void select_agent(av::sim::AgentId);
    void select_practice_agent(std::string_view id);
    void select_match_agent(std::string_view id);
    [[nodiscard]] std::uint8_t match_agent_picker_mask() const;
    [[nodiscard]] std::string_view match_agent_choice() const;
    [[nodiscard]] std::uint8_t allowed_agents() const { return client_.kits().mask; }
    [[nodiscard]] bool abilities_enabled() const { return allowed_agents() != 0; }
    [[nodiscard]] bool force_default_model() const { return client_.kits().forceDefault; }
    [[nodiscard]] av::sim::AgentId selected_agent() const { return client_.kits().selected; }
    [[nodiscard]] const av::sim::AbilityView& ability_view(bool opponent = false) const
    {
        return client_.kits().seats[client_.seat() ^ static_cast<unsigned>(opponent)];
    }
    [[nodiscard]] av::sim::AgentId agent(bool opponent = false) const { return ability_view(opponent).agent; }
    [[nodiscard]] std::string_view duel_body_look(bool opponent = false) const;
    // A submitted frame may retain the view returned by duel_body_look. Pin the
    // fallback look's immutable storage until that frame has been rendered.
    [[nodiscard]] std::shared_ptr<const std::string> duel_look_storage(bool opponent = false) const
    {
        return opponent ? duel_enemy_agent_ : duel_own_agent_;
    }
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
        if (connection_.bot) return killfeed::duel_bot_name(connection_.bot_rank);
        if (client_.in_arena()) {
            const auto& latest = client_.latest();
            if (latest.arenaWaiting && latest.duel && !client_.watching())
                return killfeed::duel_bot_name("gold");
            return std::string(client_.player_name(latest.players[1 - client_.seat()].id));
        }
        return opponent_name_;
    }
    [[nodiscard]] const std::string& weapon() const { return loadout_.weapon().id; }
    [[nodiscard]] std::string_view start_weapon() const { return loadout_.start_weapon(); }
    [[nodiscard]] std::string_view slot_weapon(int slot) const;
    [[nodiscard]] std::string_view remote_start_weapon() const { return remote_primary_weapon_; }
    [[nodiscard]] std::string_view remote_slot_weapon(int slot, std::string_view sampled_loadout = {}) const;
    [[nodiscard]] double weapon_reload_seconds(std::string_view id) const;
    [[nodiscard]] double weapon_equip_seconds(int slot, std::string_view id) const;
    void set_opponent_name(std::string name) { opponent_name_ = std::move(name); }
    [[nodiscard]] bool waiting_for_opponent() const
    {
        const auto& snapshot = client_.latest();
        const bool waiting = snapshot.arenaWaiting || !snapshot.duel ||
            snapshot.duel->phase == av::net::DuelPhase::waiting;
        return waiting;
    }
    enum class WaitingRangeView { match, loading, range };
    [[nodiscard]] static bool has_waiting_range(std::string_view mode);
    [[nodiscard]] WaitingRangeView waiting_range_view(bool prepared) const;
    [[nodiscard]] bool can_run_waiting_range() const
    {
        return waiting_range_view(true) == WaitingRangeView::range;
    }
    void set_own_name(std::string_view name)
    {
        if (name != own_name_) own_name_ = av::player_name_for_wire(name);
    }
    void set_duel_agents(std::string_view own, std::string_view enemy)
    {
        if (!own.empty() && own != *duel_own_agent_)
            duel_own_agent_ = std::make_shared<const std::string>(own);
        if (!enemy.empty() && enemy != *duel_enemy_agent_)
            duel_enemy_agent_ = std::make_shared<const std::string>(enemy);
    }
    void set_duel_colors(int own, int enemy, std::optional<int> color_override)
    {
        duel_own_color_ = own;
        duel_enemy_color_ = enemy;
        portrait_color_override_ = color_override;
    }
    [[nodiscard]] av::net::DuelLook scoreboard_look(std::uint64_t session) const;
    [[nodiscard]] std::string own_label() const { return own_name_.empty() ? "Player" : own_name_; }
    [[nodiscard]] auto duel_scoreboard() const { return duel_scoreboard_stats(scoreboard_results_); }
    [[nodiscard]] const auto& room_nonce() const { return connection_.token.nonce; }
    [[nodiscard]] bool match_chat_available() const
    {
        return socket_ && client_.status() == av::net::Client::Status::connected;
    }
    [[nodiscard]] bool pvp_mode() const { return connection_.mode == "pvp"; }
    [[nodiscard]] int scoreboard_assists(std::uint64_t session) const;
    [[nodiscard]] const std::array<ScoreboardStats, 2>& pvp_scoreboard() const { return pvp_stats_; }
    [[nodiscard]] ScoreboardHud scoreboard_hud(const PlayerRankPoll& ranks = {}) const;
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
        skins[av::net::playerModelSlot] = model_.empty() ? look_ : model_;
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
    // Announce the cosmetic look even when the Duel has no ability kit.
    void set_duel_look(std::string_view agent, int color)
    {
        if (selected_agent() == av::sim::AgentId::none && !agent_look_.empty()) agent = agent_look_;
        auto look = av::net::duel_look(agent, color);
        if (look == look_) return;
        look_ = std::move(look);
        set_skins(tracer_skins_);
    }
    [[nodiscard]] av::net::DuelLook opponent_look(int own_color) const
    {
        const int other = (own_color + 1) % 8;
        auto look = av::net::parse_duel_look(client_.remote_skins()[av::net::playerModelSlot])
            .value_or(av::net::DuelLook{"vulcan", other});
        if (look.color == own_color) look.color = other;
        return look;
    }
    void set_inspect_clips(std::array<bool, 3> clips) { inspect_clips_ = clips; }
    [[nodiscard]] std::optional<av::net::ObservedView> observed_presentation(double alpha) const;
    [[nodiscard]] std::string observed_slot_weapon(int slot, double alpha) const;
    [[nodiscard]] int active_slot() const { return loadout_.active(); }
    [[nodiscard]] int magazine() const { return gun_.magazine; }
    [[nodiscard]] double look_zoom(const PlayerSettings& player) const
    {
        return av::sim::look_sensitivity(gun_, loadout_.weapon(), desired_zoom_, player.ads, player.scope);
    }
    [[nodiscard]] int reserve() const { return loadout_.weapon().reserveAmmo; }
    [[nodiscard]] bool preview() const { return false; }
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
        if (door_projectiles_) return &*door_projectiles_;
        return connection_.terrain ? &connection_.terrain->projectiles : nullptr;
    }
    [[nodiscard]] std::array<float, 3> local_feet() const
    {
        const auto feet = client_.local_pose();
        return {static_cast<float>(feet.x), static_cast<float>(feet.y), static_cast<float>(feet.z)};
    }
    [[nodiscard]] bool is_death_paused() const { return paused_death_tick_.has_value(); }
    bool stage_map(const MapLoadIdentity& load, std::shared_ptr<av::net::MovementMap> terrain);
    void fail_map_load(const MapLoadIdentity& load);
    bool adopt_authoritative_map(std::string_view map, std::uint32_t map_generation,
                                 std::shared_ptr<av::net::MovementMap> terrain);
    [[nodiscard]] bool host() const
    {
        const auto& duel = client_.latest().duel;
        if (connection_.mode == "practice" && duel && !client_.latest().players[0].id)
            return true;
        return !client_.in_arena() && duel && duel->slot == 0;
    }
    [[nodiscard]] bool paused() const
    {
        const auto& duel = client_.latest().duel;
        return duel && duel->paused;
    }
    [[nodiscard]] bool can_change_map() const
    {
        return host() || (client_.public_arena() && !client_.watching());
    }
    void request_map(std::string_view map)
    {
        client_.request_map(map);
        if (host()) queued_map_.assign(map);
    }
    void pause() { client_.duel_control(av::net::DuelControl::pause); }
    void resume() { client_.duel_control(av::net::DuelControl::resume); }
    void end_session() { client_.duel_control(av::net::DuelControl::endSession); }
    void skip_scene() { client_.duel_control(av::net::DuelControl::skip); }
    void flag_scene(av::net::DuelFlagReason reason);
    // A Duel is loaded and accepts loadout changes.
    [[nodiscard]] av::net::DeathmatchPhaseState deathmatch_phase_state() const;
    [[nodiscard]] bool waiting_to_buy() const;
    [[nodiscard]] bool can_buy() const
    {
        const auto& duel = client_.latest().duel;
        return waiting_to_buy() || (!client_.watching() && duel && av::net::duel_buy_phase(duel->phase));
    }
    void buy_weapon(std::string_view weapon);
    void buy_armor(std::string_view kind)
    {
        client_.buy_armor(kind);
        bought_armor_ = kind;
    }
    [[nodiscard]] const std::string& bought_armor() const { return bought_armor_; }

private:
    std::string bought_armor_;
    std::string waiting_purchase_;
    bool arena_activity_ = false;
    av::net::Tick arena_activity_sent_ = 0;
    [[nodiscard]] const av::sim::WeaponDefinition* observed_weapon(const av::net::ObservedSample&) const;
    void reconcile_weapon(const av::net::Snapshot&, const av::net::PlayerState&);
    av::net::PlayerState predict(av::net::PlayerState, const av::sim::PlayerInput&);
    void combat_feedback(DrillAudio*, bool streak_announcements);
    void reset_map_doors();
    void sync_map_doors();
    void round_audio(DrillAudio&, const av::net::Snapshot&);
    void sync_duel(const std::optional<av::net::DuelState>& duel);
    void record_result(const av::net::DuelResult&, std::size_t seat);
    RoomConnection connection_;
    av::sim::MapDoors map_doors_;
    std::optional<std::pair<std::uint32_t, std::uint32_t>> door_audio_round_;
    std::optional<av::sim::CollisionWorld> door_collision_;
    std::uint32_t wall_generation_ = 0;
    std::uint64_t standing_walls_ = 0;
    std::vector<av::sim::ProjectileTriangle> wall_solids_;
    std::optional<av::sim::ProjectileWorld> door_projectiles_;
    std::filesystem::path root_;
    struct StagedMap {
        MapLoadIdentity identity;
        std::shared_ptr<av::net::MovementMap> terrain;
    };
    std::optional<StagedMap> staged_map_;
    av::sim::MovementRules rules_;
    av::sim::AbilityRules neon_prediction_rules_;
    av::sim::AbilityState neon_prediction_;
    std::uint8_t neon_prediction_buttons_ = 0;
    av::sim::WeaponRules weapons_;
    av::net::PlayerLoadoutRules loadout_rules_;
    av::net::SmokeTable smoke_table_;
    SnapshotSightSmokes minimap_smokes_;
    std::vector<av::net::RoomEvent> incoming_events_;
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
    struct MeleeAudioState {
        std::uint64_t actor{};
        std::uint16_t age{};
        std::uint8_t burst{};
    };
    std::array<MeleeAudioState, av::net::roomCapacity> melee_audio_states_{};
    av::net::ShotEvent bucky_lead_{};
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
    bool observed_left_handed_{};
    std::string model_, look_;
    std::string_view agent_look_; // An entry of duel_agents used when the session has no active kit.
    std::array<bool, 3> inspect_clips_{};
    CombatParticipantReport combat_participant_;
    std::optional<av::net::KillEvent> death_kill_;
    std::array<std::optional<av::net::Tick>, 2> dead_since_;
    std::optional<av::net::Tick> reveal_tick_;
    bool scene_fade_hold_{};
    mutable DuelBlind duel_blind_;
    av::net::Tick combat_life_ended_{};
    std::uint64_t combat_opponent_{};
    std::uint32_t combat_generation_{};
    std::optional<av::net::Tick> paused_death_tick_;
    std::optional<av::net::DuelFlagReason> pending_flag_;
    std::pair<std::uint32_t, std::uint32_t> pending_flag_scene_;
    std::string flag_notice_;
    av::net::Tick flag_notice_until_ = 0;
    std::string opponent_name_, own_name_;
    OpponentFound opponent_found_;
    std::vector<DrillKillEvent> kills_; // The shared banner consumes an append-only history.
    // Duel killfeed: rows plus the wall holes and last hit per shot that decide the wallbang icon.
    struct ShotHoles {
        std::uint32_t shot{};
        std::vector<killfeed::Point> points;
    };
    struct LastHit {
        std::uint32_t shot{};
        killfeed::Point origin{}, point{};
        std::uint64_t player{};
    };
    struct KillActors {
        std::uint32_t generation{};
        std::size_t seat{};
        bool watching{};
        std::array<std::uint64_t, 2> sessions{};
        std::array<std::string, 2> names;
        std::array<av::net::DuelLook, 2> looks;
    };
    void receive_packet(std::string_view, av::net::Tick);
    void remember_kill_actors();
    unsigned note_kill(const av::net::KillEvent&, std::size_t seat, const KillActors* actors);
    std::vector<KillActors> kill_actors_;
    std::uint32_t gun_kill_count(std::uint64_t owner) const;
    std::vector<KillFeedEntry> killfeed_;
    // Kills in a row by session id: the arena swaps seats and opponents between scenes.
    std::map<std::uint64_t, unsigned> round_kill_counts_;
    bool bot_practice_{};
    std::array<ShotHoles, 8> shot_holes_;
    std::array<std::optional<LastHit>, 2> last_hit_;
    double confirmed_hit_until_{};
    double last_slot_change_seconds_{0.0};
    std::optional<double> inspect_start_;
    std::optional<double> material_inspect_start_;
    std::optional<double> material_round_start_;
    std::array<std::string, 3> slot_keys_{"1", "2", "3"};
    unsigned kill_streak_{};
    std::uint32_t hit_audio_shot_{};
    bool hit_audio_head_{};
    std::uint32_t victim_audio_shot_{};
    bool victim_audio_head_{};
    std::uint32_t audio_generation_{};
    // Scene smoke form tick per scene slot, so each smoke sounds once; reset per round.
    std::array<std::uint32_t, av::net::maxSceneSmokes> scene_smoke_form_{};
    std::uint32_t scene_smoke_round_{};
    std::optional<av::net::Tick> countdown_second_;
    bool fight_cue_played_{}, result_cue_played_{};
    DuelAnnouncer announcer_;
    std::map<std::uint64_t, std::uint32_t> dm_lives_;
    std::uint32_t dm_map_ = 0, dm_life_ = 0;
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
    std::bitset<259> held_;
    bool roster_jump_{};
    bool waiting_range_roam_{};
    bool ultimate_pressed_{};
    std::optional<std::uint32_t> round_;
    av::net::SightTracker sight_tracker_;
    struct DeathmatchSight {
        std::uint32_t life{};
        av::net::SightTracker tracker;
        av::net::SightBlockers blockers{UINT32_MAX, UINT32_MAX, UINT32_MAX};
        bool visible{};
        std::optional<av::net::Tick> death;
    };
    std::unordered_map<std::uint64_t, DeathmatchSight> dm_sight_;
    std::optional<av::net::Tick> dm_sight_tick_;
    av::net::SightBlockers minimap_blockers_{};
    std::uint32_t remote_audio_blocker_ = UINT32_MAX;
    bool enemy_visible_on_minimap_{false};
    bool enemy_death_minimap_latched_{false};
    bool enemy_death_minimap_visible_{false};
    av::sim::Vec3 round_spawn_{};
    av::net::Tick round_start_tick_{0};
    [[nodiscard]] bool can_equip_slot(int slot) const;
    std::pair<std::uint32_t, av::net::Tick> deathmatch_rotation_{};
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
    struct ClickControls {
        std::array<std::int8_t, 2> move_axes;
        std::uint32_t stance;
        int zoom;
    };
    // Ordered motion and the controls at the first fire press.
    struct LookStep {
        std::int64_t dx;
        std::int64_t dy;
        int zoom;
        std::optional<ClickControls> click;
    };
    std::vector<LookStep> look_steps_;
    // Yaw and pitch in degrees at the fire press that set click_.
    struct ClickView {
        double yaw, pitch;
        std::optional<av::net::ShotView> displayed;
        ClickControls controls;
        std::optional<DisplayedDuelTarget> target;
    };
    std::optional<ClickView> click_view_;
    bool crouch_toggled_{};
    std::optional<av::sim::PlayerState> previous_before_borrow_;
    bool kayo_arms_{true};
    std::shared_ptr<const std::string> duel_own_agent_{std::make_shared<const std::string>("vulcan")};
    std::shared_ptr<const std::string> duel_enemy_agent_{std::make_shared<const std::string>("vulcan")};
    int duel_own_color_{-1};
    int duel_enemy_color_{-1};
    std::optional<int> portrait_color_override_;
    [[nodiscard]] av::net::DuelLook portrait_look(bool opponent = false) const;
    av::net::Tick next_server_agent_request_{};
    std::optional<av::sim::AgentId> pending_agent_selection_;
    av::net::Tick agent_selection_expires_{};
    std::uint64_t agent_selection_revision_{};
    float capture_fire_seconds_{-1.f};
    float capture_reload_seconds_{-1.f};
    float capture_ads_{0.f};
    mutable av::TourDeForcePresentation tour_de_force_;
    mutable aimval::HandTracker hand_tracker_; // Start time of the hand clip on screen.
    std::array<ReplicatedAbilityState, av::net::roomCapacity> replicated_abilities_{};
    std::optional<std::uint64_t> replicated_kits_revision_;
};

}
