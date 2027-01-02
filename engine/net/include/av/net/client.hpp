#pragma once

#include "av/net/deathmatch_report.hpp"
#include "av/net/combat_loadout.hpp"
#include "av/net/viewed_hush_status.hpp"
#include "av/net/moves.hpp"
#include "av/net/map_load_ready.hpp"
#include "av/net/network_diagnostics.hpp"
#include "av/net/experimental_jitter_buffer.hpp"
#include "av/net/move_timing.hpp"
#include "av/net/client_types.hpp"
#include "av/net/snapshots.hpp"
#include "av/sim/collision.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>

namespace av::net {

inline constexpr Tick remoteBufferTicks = 1;
inline constexpr std::size_t remoteRingSize = 32;
inline constexpr double maxExtrapolationSeconds = 0.050;
inline constexpr double remoteExtrapolationDampingSeconds = 0.100;
inline constexpr double remoteSmoothingSeconds = 0.085;
inline constexpr double remoteSnapDistance = 8.0;
inline constexpr double remoteMaxCorrectionSpeed = 15.0;
inline constexpr double correctionBaseSmoothingSeconds = 0.070;
inline constexpr double correctionMaxSmoothingSeconds = 0.140;
inline constexpr double correctionSnapDistance = 12.0;
inline constexpr double correctionMaxSpeed = 24.0;
inline constexpr double correctionSettleEpsilon = 1e-4;
inline constexpr Tick maxAdaptiveBufferTicks = 8;
static_assert(maxAdaptiveBufferTicks == ExperimentalJitterBuffer::maxExtra);
inline constexpr Tick adaptiveBufferDecayTicks = tickRate / 2;
// A reserved seat can refuse a reconnect until its previous peer times out. Keep
// trying for the room's reconnect window before giving up.
inline constexpr Tick rejoinTimeout = emptyRoomTimeout + peerTimeout;

enum class CorrectionMode : std::uint8_t { snap, blend };

struct PlayerPose {
    std::uint64_t id = 0;
    double x = 0;
    double y = 0;
    double z = 0;
};

struct RemoteView {
    ShotView time;
    PlayerPose player;
    double crouch = 0;
    sim::Vec3 velocity{};
    double yaw = 0;
    double pitch = 0;
    bool grounded = true;
    WeaponSnapshot weapon{};
    double extrapolatedSeconds = 0;
    double fireSeconds = weapon.slot && weapon.fireAge >= fireAgeBias && weapon.fireAge < 65535
        ? (weapon.fireAge - fireAgeBias) / double(tickRate) + extrapolatedSeconds : -1.0;
    std::string_view duel_loadout{}; // Owned by the sampled snapshot.
    const DeathmatchPresentation* dm_presentation{}; // Owned by the sampled snapshot.
};

struct ObservedSample {
    PlayerState player;
    Tick tick = 0;
    std::uint64_t sequence = 0;
    DuelState duel;
    std::optional<ObservedWeaponPose> pose;
};

struct ObservedView {
    ObservedSample older, newer;
    double fraction = 0;
};

struct NetworkStats {
    std::optional<double> rttMs;
    std::optional<double> packetLossPercent;
};

class Client {
public:
    using Clock = std::chrono::steady_clock;
    enum class Status { joining, connected, timedOut };

    explicit Client(RoomToken token, PredictMove predict,
                    std::function<Clock::time_point()> now = Clock::now,
                    GameProtocol protocol = GameProtocol::current);
    // Supply the actual displayed views if render and input sampling are separate.
    [[nodiscard]] std::string step(Tick localTick, sim::PlayerInput input,
                                   const ShotViews* shotViews = nullptr);
    // Scale elapsed time before sampling a move so no sampled input is skipped.
    [[nodiscard]] double move_clock_rate() const
    {
        if (status_ != Status::connected) return 1.0;
        if (!experimentalMoveLeadRecoveryEnabled_)
            return currentLocalTick_ < drainMoveLeadUntil_ ? 0.75 : 1.0;
        // receive() is commonly called with the next input tick, before step().
        // Use the newer observation/step tick; never treat that as regressed time.
        // The wall deadline also expires old evidence after a long render stall.
        if (!lastLeadFeedbackAt_) return 1.0;
        const auto now = now_();
        if (now < *lastLeadFeedbackAt_ ||
            now - *lastLeadFeedbackAt_ >= std::chrono::milliseconds(100)) return 1.0;
        return moveLeadRecovery_.clock_rate(std::max(currentLocalTick_, lastLeadFeedbackTick_));
    }
    void receive(std::string_view packet, Tick localTick);
    // Keeps the prediction and weapon rebase callbacks, drops every other
    // connection baseline and starts the handshake over with a fresh credential.
    void reconnect(RoomToken token);
    [[nodiscard]] std::string leave();
    [[nodiscard]] const ArenaKits& kits() const { return kits_; }
    [[nodiscard]] sim::AgentId appearance_agent(std::uint64_t actor) const {
        for (const auto& entry : appearanceAgents_)
            if (actor && entry.id == actor) return entry.agent;
        return sim::AgentId::none;
    }
    // Changes on accepted kit data or explicit kit resets, not on render frames.
    [[nodiscard]] std::uint64_t kits_revision() const { return kitsRevision_; }
    // The shooter's gun when it fired, with its fire mode after a dot ("classic.alt"), read from the
    // snapshots around the shot. Empty once those snapshots are gone.
    [[nodiscard]] std::string shot_weapon(const RoomEvent& event, const PlayerLoadoutRules& rules) const;
    [[nodiscard]] std::string select_agent(sim::AgentId, bool practice = false);
    [[nodiscard]] std::string arena_choice(ArenaChoice choice, std::uint64_t target = 0);
    [[nodiscard]] std::string arena_name(std::string_view name);
    [[nodiscard]] std::string_view player_name(std::uint64_t session) const;
    [[nodiscard]] std::string_view deathmatch_held_weapon(std::uint64_t session) const;
    [[nodiscard]] std::string movement_report() const;
    using Extension = std::function<void(Kind, std::string_view)>;
    void set_extension(Extension receive) { extension_ = std::move(receive); }
    [[nodiscard]] std::string extension(Kind kind, std::string_view body);
    [[nodiscard]] std::string arena_crosshair(std::string_view profile);
    [[nodiscard]] const std::string& observed_crosshair() const { return observedCrosshair_; }
    [[nodiscard]] const SlotSkins& observed_skins() const { return observedSkins_[seat_]; }
    [[nodiscard]] std::uint64_t observed_actor() const { return watching_; }
    [[nodiscard]] bool observed_appearance_valid() const { return watching_ && observedSkinsValid_; }
    [[nodiscard]] bool observed_appearance_pending() const {
        return watching_ && observedViewSupported_ && !observedSkinsValid_;
    }
    [[nodiscard]] std::optional<ObservedView> observed_view(std::uint16_t fraction) const;
    void set_observed_input(bool leftHanded, std::uint8_t slot, std::optional<std::uint16_t> inspectTicks)
    {
        observedInput_ = ObservedViewInput{leftHanded, slot, slot ? inspectTicks : std::nullopt};
    }
    [[nodiscard]] std::uint64_t watching() const { return watching_; }
    [[nodiscard]] bool public_arena() const { return token_.room == arenaRoomId; }
    [[nodiscard]] bool in_arena() const { return public_arena() || !roster_.empty(); }
    [[nodiscard]] std::vector<RoomEvent> take_events(Tick localTick);
    void take_events(Tick localTick, std::vector<RoomEvent>& result);
    void map_ready(std::uint32_t loadId, bool success = true)
    {
        readyLoad_.reset();
        mapLoadResult_ = DuelControl::none;
        if (!loadId || !latest_.duel || latest_.duel->phase != DuelPhase::loading ||
            latest_.duel->loadId != loadId) return;
        const auto& duel = *latest_.duel;
        readyLoad_ = MapLoadIdentity{loadId, duel.mapGeneration, latest_.generation,
                                     duel.loadingMap, duel.map};
        mapLoadResult_ = success ? DuelControl::mapReady : DuelControl::mapFailed;
    }
    void duel_control(DuelControl command);
    void request_map(std::string_view map);
    void buy_weapon(std::string_view weapon);
    void buy_armor(std::string_view kind);
    void set_remote_buffer_ticks(Tick ticks);
    void set_turn_locomotion(const agents::Locomotion* locomotion);
    [[nodiscard]] std::optional<agents::PlantedTurn> remote_turn(std::uint64_t id, ShotView time) const;
    [[nodiscard]] bool parity_state_supported() const noexcept { return parityStateSupported_; }
    [[nodiscard]] bool neon_slide_accuracy_supported() const noexcept { return neonSlideAccuracySupported_; }
    void set_body_rig(std::uint64_t key) { bodyRig_ = key; }
    void request_deathmatch_boundary() { requestDeathmatchBoundary_ = true; }
    void request_static_door_breakage() { requestStaticDoorBreakage_ = true; }
    [[nodiscard]] bool static_door_breakage_supported() const { return staticDoorBreakageSupported_; }
    [[nodiscard]] SnapshotBodyView remote_body(std::uint64_t id, ShotView time) const;
    void set_weapon_reconcile(std::function<void(const Snapshot&, const PlayerState&)> rebase)
    {
        rebaseWeapon_ = std::move(rebase);
    }
    void set_skins(SlotSkins skins)
    {
        if (skins == skins_) return;
        skins_ = std::move(skins);
        skinsSynced_ = false;
        skinsSeqMin_ = sequence_ + 1;
    }
    [[nodiscard]] bool arena_afk(std::uint64_t session) const;
    [[nodiscard]] bool arena_afk_kicked() const { return arenaAfkKicked_; }
    [[nodiscard]] std::uint8_t seat() const { return seat_; }
    [[nodiscard]] bool viewed_hush_concussed() const
    {
        return av::net::viewed_hush_concussed(kits_, seat_, watching_ != 0, latest_.duel,
            snapshotAck_ != 0 && kitSequence_ == snapshotAck_);
    }
    [[nodiscard]] const SlotSkins& seat_skins(std::size_t seat) const { return (watching_ ? observedSkins_ : roomSkins_)[seat]; }
    [[nodiscard]] const SlotSkins& remote_skins() const {
        return (watching_ ? observedSkins_ : roomSkins_)[1 - seat_];
    }
    [[nodiscard]] Tick remote_buffer_ticks() const { return bufferTicks_; }
    void set_correction_mode(CorrectionMode mode) { correctionMode_ = mode; }
    [[nodiscard]] CorrectionMode correction_mode() const { return correctionMode_; }
    // Enables damped opponent extrapolation, playback clock smoothing and
    // exponential correction of snapshot discontinuities. Off by default so
    // callers that need exact raw snapshot positions keep that behavior.
    void set_remote_smoothing(bool enabled)
    {
        remoteSmoothing_ = enabled;
        if (!enabled) reset_remote_smoothing();
    }
    [[nodiscard]] bool remote_smoothing() const { return remoteSmoothing_; }
    // Adds ticks to the configured remote buffer during loss or delivery bursts
    // and slowly releases them after the link is contiguous again.
    void set_adaptive_remote_buffer(bool enabled)
    {
        adaptiveBuffer_ = enabled;
        if (!enabled) {
            adaptiveBufferExtra_ = 0;
            stableSnapshotTicks_ = 0;
            experimentalJitterBuffer_.reset();
        }
    }
    // Adaptive arrival-based policy; turn off explicitly for legacy A/B.
    void set_experimental_jitter_buffer(bool enabled)
    {
        if (experimentalJitterBufferEnabled_ == enabled) return;
        experimentalJitterBufferEnabled_ = enabled;
        experimentalJitterBuffer_.reset();
        adaptiveBufferExtra_ = stableSnapshotTicks_ = 0;
    }
    [[nodiscard]] bool experimental_jitter_buffer() const { return experimentalJitterBufferEnabled_; }
    void set_experimental_move_lead_recovery(bool enabled)
    {
        if (experimentalMoveLeadRecoveryEnabled_ == enabled) return;
        experimentalMoveLeadRecoveryEnabled_ = enabled;
        moveLeadRecovery_.reset();
        lastLeadFeedbackAt_.reset();
        lastLeadFeedbackTick_ = drainMoveLeadUntil_ = 0;
    }
    [[nodiscard]] bool experimental_move_lead_recovery() const { return experimentalMoveLeadRecoveryEnabled_; }
    [[nodiscard]] bool adaptive_remote_buffer() const { return adaptiveBuffer_; }
    [[nodiscard]] Tick adaptive_buffer_ticks() const { return adaptiveBufferExtra_; }

    [[nodiscard]] Status status() const { return status_; }
    [[nodiscard]] std::uint64_t id() const { return session_; }
    [[nodiscard]] Tick next_move_tick() const { return nextMove_; }
    [[nodiscard]] std::uint64_t snapshot_count() const { return snapshots_; }
    [[nodiscard]] const Snapshot& latest() const { return latest_; }
    [[nodiscard]] bool deathmatch_reports_supported() const { return dmReportSupported_; }
    [[nodiscard]] const DeathmatchReport* deathmatch_report() const
    {
        return latest_.deathmatchActive && !watching_ && latest_.duel && latest_.duel->phase == DuelPhase::death &&
            dmReportGeneration_ == latest_.duel->mapGeneration && dmReportDeath_ == latest_.duel->deathTick &&
            dmReportSequence_ != 0 ? &dmReport_ : nullptr;
    }
    [[nodiscard]] const std::vector<ArenaRow>& roster() const { return roster_; }
    [[nodiscard]] const PlayerState& predicted() const { return predicted_; }
    [[nodiscard]] PlayerPose local_pose() const;
    [[nodiscard]] std::optional<RemoteView> remote_view(std::uint16_t fraction = 0) const;
    [[nodiscard]] ShotView deathmatch_playback(std::uint16_t fraction) const;
    [[nodiscard]] RemoteView deathmatch_view(const DeathmatchPlayer& target, ShotView time) const;
    [[nodiscard]] const DeathmatchPlayer* deathmatch_actor_at(
        Tick tick, std::uint64_t actor, std::uint32_t life, std::uint8_t slot) const;
    [[nodiscard]] std::optional<RemoteView> remote_view(std::uint16_t fraction,
        const sim::CollisionWorld& world, const sim::Capsule& capsule) const;
    [[nodiscard]] std::uint64_t correction_count() const { return corrections_; }
    [[nodiscard]] const NetworkStats& network_stats() const { return networkStats_; }
    [[nodiscard]] const NetworkDiagnostics& network_diagnostics() const { return networkDiagnostics_; }
    // On-demand measurement of a sampled authoritative remote view, not RTT or display latency.
    [[nodiscard]] std::optional<RemoteSampleTiming> remote_sample_timing(ShotView sampled) const;
    [[nodiscard]] const std::array<std::optional<double>, roomCapacity>& duel_pings() const { return duelPings_; }

private:
    Extension extension_;
    std::uint64_t extensionSequence_{};
    void reconcile(const Snapshot& snapshot);
    void record_snapshot(const Header& header, Clock::time_point now);
    void update_network_stats(Clock::time_point now);
    void decay_correction();
    void reset_remote_smoothing();
    void update_adaptive_buffer(Tick tickGap, std::uint64_t sequenceGap);
    [[nodiscard]] double remote_playback_tick(std::uint16_t fraction) const;

    struct PredictedMove {
        sim::PlayerInput input;
        PlayerState state;
        bool simulated = false;
    };

    struct PacketTime {
        std::uint64_t sequence = 0;
        Clock::time_point time;
        Tick moveTick = 0;
    };

    struct RttSample {
        Clock::time_point time;
        double ms;
    };

    RoomToken token_;
    GameProtocol protocol_;
    PredictMove predict_;
    std::function<void(const Snapshot&, const PlayerState&)> rebaseWeapon_;
    std::function<Clock::time_point()> now_;
    std::array<PacketTime, 256> inputSendTimes_{};
    std::uint64_t newestMeasuredAck_ = 0;
    std::uint64_t leadAdjustedThrough_ = 0;
    Tick drainMoveLeadUntil_ = 0;
    bool experimentalMoveLeadRecoveryEnabled_ = true;
    ExperimentalMoveLeadRecovery moveLeadRecovery_;
    Tick lastLeadFeedbackTick_ = 0;
    std::optional<Clock::time_point> lastLeadFeedbackAt_;
    std::uint64_t positionCorrections_ = 0;
    std::deque<RttSample> rttSamples_;
    std::uint64_t lossBaseline_ = 0;
    std::uint64_t newestSnapshot_ = 0;
    std::deque<PacketTime> snapshotHighs_;
    std::set<std::uint64_t> receivedSnapshots_;
    std::optional<Clock::time_point> nextStatsUpdate_;
    NetworkStats networkStats_;
    NetworkDiagnostics networkDiagnostics_;
    SnapshotArrivalDiagnostics snapshotArrivalDiagnostics_;
    std::optional<Clock::time_point> lastDecodedSnapshotReceivedAt_;
    Tag nonce_ = random_tag();
    std::optional<Challenge> proof_;
    Tag key_{};
    Status status_ = Status::joining;
    std::optional<Tick> started_;
    Tick joinTimeout_ = peerTimeout;
    Tick nextRetry_ = 0;
    Tick firstConnect_ = 0;
    Tick nextMove_ = 0;
    Tick lastPacket_ = 0;
    std::uint64_t session_ = 0;
    std::uint64_t sequence_ = 0;
    std::uint64_t snapshotAck_ = 0;
    bool shotAimSupported_ = false;
    bool advertiseRoundClock_ = true;
    std::uint64_t bodyRig_{};
    unsigned bodyConnectAttempts_{};
    unsigned eventWeaponAttempts_ = 0;
    unsigned parityConnectAttempts_ = 0;
    unsigned observedConnectAttempts_ = 0;
    unsigned dmPresentationConnectAttempts_ = 0;
    unsigned neonSlideAccuracyConnectAttempts_ = 0;
    unsigned dmNamesConnectAttempts_ = 0;
    unsigned dmAssistsConnectAttempts_ = 0;
    unsigned deathmatchBoundaryConnectAttempts_ = 0;
    bool requestDeathmatchBoundary_ = false;
    std::uint32_t wallGeometryGeneration_ = 0;
    unsigned wallGeometryParts_ = 0;
    std::vector<DeathmatchWall> wallGeometry_;
    std::shared_ptr<const std::vector<DeathmatchWall>> completeWallGeometry_;
    unsigned dmReportConnectAttempts_ = 0;
    unsigned dmKillActorsConnectAttempts_ = 0;
    bool dmKillActorsSupported_ = false;
    bool dmAssistsSupported_ = false;
    unsigned doorDamageConnectAttempts_ = 0;
    bool doorDamageSupported_ = false;
    bool requestStaticDoorBreakage_ = false;
    unsigned staticDoorBreakageConnectAttempts_ = 0;
    bool staticDoorBreakageSupported_ = false;
    bool dmReportSupported_ = false;
    std::uint32_t dmReportGeneration_ = 0;
    Tick dmReportDeath_ = 0;
    std::uint64_t dmReportSequence_ = 0;
    DeathmatchReport dmReport_;
    bool dmPresentationSupported_ = false;
    bool neonSlideAccuracySupported_ = false;
    bool dmNamesSupported_ = false;
    bool observedViewSupported_ = false;
    bool parityStateSupported_ = false;
    std::uint64_t eventAck_ = 0;
    Tick eventClock_ = 0, localEventClock_ = 0;
    std::deque<RoomEvent> events_;
    std::uint64_t snapshots_ = 0;
    struct RingEntry {
        struct Turn {
            std::uint64_t id;
            std::uint32_t life;
            sim::PlayerState movement;
            agents::PlantedTurn state;
        };
        std::uint64_t sequence = 0;
        Snapshot snapshot;
        std::vector<Turn> turns;
    };
    void advance_remote_turns(RingEntry& entry, const RingEntry* previous);
    const agents::Locomotion* turnLocomotion_ = nullptr;
    std::optional<TurnTuning> turnTuning_;
    Snapshot latest_;
    Tick rosterTick_ = 0;
    Tick arenaAfkTick_ = 0;
    std::vector<std::uint64_t> arenaAfkPlayers_;
    bool arenaAfkKicked_ = false;
    std::uint64_t duelPingsSequence_ = 0;
    std::array<std::optional<double>, roomCapacity> duelPings_{};
    std::uint64_t watching_ = 0;
    std::string observedCrosshair_;
    std::optional<ObservedViewInput> observedInput_;
    std::array<SlotSkins, roomCapacity> observedSkins_{};
    bool observedSkinsValid_ = false;
    std::vector<ArenaRow> roster_, pendingRoster_;
    Tick rosterStateTick_ = 0;
    std::vector<ArenaRow> rosterState_;
    Tick rosterLookTick_ = 0;
    struct RosterLook {
        std::string look, weapon, name;
        std::uint64_t sequence = 0;
    };
    std::string publishedName_;
    unsigned nameAttempts_ = 0;
    std::map<std::uint64_t, RosterLook> rosterLooks_;
    std::deque<RingEntry> ring_;
    Tick bufferTicks_ = remoteBufferTicks;
    CorrectionMode correctionMode_ = CorrectionMode::snap;
    Tick currentLocalTick_ = 0;
    Tick lastSnapshotLocalTick_ = 0;
    SnapshotHistory history_;
    MoveBatch batch_;
    SlotSkins skins_;
    struct PendingControl {
        std::uint32_t round = 0, mapGeneration = 0;
        DuelControl command = DuelControl::none;
        std::string map;
        Tick since = 0;
    };
    std::optional<PendingControl> duelControl_;
    ArenaKits kits_;
    // Round transitions reset ability simulation, while a continuing actor keeps its appearance.
    struct AppearanceAgent { std::uint64_t id{}; sim::AgentId agent{sim::AgentId::none}; };
    std::array<AppearanceAgent, roomCapacity> appearanceAgents_{};
    std::uint64_t kitSequence_ = 0;
    std::uint64_t kitsRevision_ = 0;
    std::uint8_t seat_ = 0;
    std::array<SlotSkins, roomCapacity> roomSkins_{};
    bool skinsSynced_ = false;
    std::uint64_t skinsSeqMin_ = 0;
    std::optional<MapLoadIdentity> readyLoad_;
    DuelControl mapLoadResult_ = DuelControl::none;
    std::deque<PredictedMove> pending_;
    sim::PlayerInput replayHeld_;
    PlayerState predicted_;
    sim::Vec3 correction_{};
    double correctionTau_ = correctionBaseSmoothingSeconds;
    bool spawned_ = false;
    std::uint64_t corrections_ = 0;
    bool remoteSmoothing_ = false;
    bool adaptiveBuffer_ = false;
    bool experimentalJitterBufferEnabled_ = true;
    ExperimentalJitterBuffer experimentalJitterBuffer_;
    Tick adaptiveBufferExtra_ = 0;
    Tick stableSnapshotTicks_ = 0;
    mutable bool remoteClockValid_ = false;
    mutable double remoteClock_ = 0.0;
    mutable double remoteClockLastNow_ = 0.0;
    mutable bool remoteSmoothValid_ = false;
    mutable std::uint64_t remoteSmoothId_ = 0;
    mutable sim::Vec3 remoteSmoothPosition_{};
    mutable double remoteSmoothCrouch_ = 0.0;
    mutable double remoteSmoothLastNow_ = 0.0;
};

} // namespace av::net
