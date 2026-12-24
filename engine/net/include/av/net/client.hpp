#pragma once

#include "av/net/moves.hpp"
#include "av/net/client_types.hpp"
#include "av/net/snapshots.hpp"
#include "av/sim/collision.hpp"

#include <array>
#include <chrono>
#include <deque>
#include <functional>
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
                    std::function<Clock::time_point()> now = Clock::now);
    // Supply the actual displayed views if render and input sampling are separate.
    [[nodiscard]] std::string step(Tick localTick, sim::PlayerInput input,
                                   const ShotViews* shotViews = nullptr);
    void receive(std::string_view packet, Tick localTick);
    // Keeps the prediction and weapon rebase callbacks, drops every other
    // connection baseline and starts the handshake over with a fresh credential.
    void reconnect(RoomToken token);
    [[nodiscard]] std::string leave();
    [[nodiscard]] const ArenaKits& kits() const { return kits_; }
    [[nodiscard]] std::string select_agent(sim::AgentId);
    [[nodiscard]] std::string arena_choice(ArenaChoice choice, std::uint64_t target = 0);
    [[nodiscard]] std::string arena_name(std::string_view name);
    [[nodiscard]] std::string movement_report() const;
    [[nodiscard]] std::string arena_crosshair(std::string_view profile);
    [[nodiscard]] const std::string& observed_crosshair() const { return observedCrosshair_; }
    [[nodiscard]] const SlotSkins& observed_skins() const { return roomSkins_[seat_]; }
    [[nodiscard]] std::uint64_t watching() const { return watching_; }
    [[nodiscard]] bool in_arena() const { return token_.room == arenaRoomId; }
    [[nodiscard]] std::vector<RoomEvent> take_events(Tick localTick);
    void map_ready(std::uint32_t loadId, bool success = true)
    {
        readyLoad_ = loadId;
        mapLoadResult_ = success ? DuelControl::mapReady : DuelControl::mapFailed;
    }
    void duel_control(DuelControl command);
    void request_map(std::string_view map);
    void buy_weapon(std::string_view weapon);
    void buy_armor(std::string_view kind);
    void set_remote_buffer_ticks(Tick ticks);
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
    [[nodiscard]] std::uint8_t seat() const { return seat_; }
    [[nodiscard]] const SlotSkins& remote_skins() const { return roomSkins_[1 - seat_]; }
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
        }
    }
    [[nodiscard]] bool adaptive_remote_buffer() const { return adaptiveBuffer_; }
    [[nodiscard]] Tick adaptive_buffer_ticks() const { return adaptiveBufferExtra_; }

    [[nodiscard]] Status status() const { return status_; }
    [[nodiscard]] std::uint64_t id() const { return session_; }
    [[nodiscard]] Tick next_move_tick() const { return nextMove_; }
    [[nodiscard]] std::uint64_t snapshot_count() const { return snapshots_; }
    [[nodiscard]] const Snapshot& latest() const { return latest_; }
    [[nodiscard]] const std::vector<ArenaRow>& roster() const { return roster_; }
    [[nodiscard]] const PlayerState& predicted() const { return predicted_; }
    [[nodiscard]] PlayerPose local_pose() const;
    [[nodiscard]] std::optional<RemoteView> remote_view(std::uint16_t fraction = 0) const;
    [[nodiscard]] std::optional<RemoteView> remote_view(std::uint16_t fraction,
        const sim::CollisionWorld& world, const sim::Capsule& capsule) const;
    [[nodiscard]] std::uint64_t correction_count() const { return corrections_; }
    [[nodiscard]] const NetworkStats& network_stats() const { return networkStats_; }

private:
    void reconcile(const Snapshot& snapshot);
    void record_snapshot(const Header& header, Clock::time_point now);
    void update_network_stats(Clock::time_point now);
    void decay_correction();
    void reset_remote_smoothing();
    void update_adaptive_buffer(Tick tickGap, std::uint64_t sequenceGap);

    struct PredictedMove {
        sim::PlayerInput input;
        PlayerState state;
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
    PredictMove predict_;
    std::function<void(const Snapshot&, const PlayerState&)> rebaseWeapon_;
    std::function<Clock::time_point()> now_;
    std::array<PacketTime, 256> inputSendTimes_{};
    std::uint64_t newestMeasuredAck_ = 0;
    std::uint64_t leadAdjustedThrough_ = 0;
    bool trimIdleLead_ = false;
    std::uint64_t positionCorrections_ = 0;
    std::deque<RttSample> rttSamples_;
    std::uint64_t lossBaseline_ = 0;
    std::uint64_t newestSnapshot_ = 0;
    std::deque<PacketTime> snapshotHighs_;
    std::set<std::uint64_t> receivedSnapshots_;
    std::optional<Clock::time_point> nextStatsUpdate_;
    NetworkStats networkStats_;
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
    std::uint64_t eventAck_ = 0;
    Tick eventClock_ = 0, localEventClock_ = 0;
    std::deque<RoomEvent> events_;
    std::uint64_t previousSequence_ = 0;
    std::uint64_t snapshots_ = 0;
    struct RingEntry {
        std::uint64_t sequence = 0;
        Snapshot snapshot;
    };
    Snapshot previous_;
    Snapshot latest_;
    Tick rosterTick_ = 0;
    std::uint64_t watching_ = 0;
    std::string observedCrosshair_;
    std::vector<ArenaRow> roster_, pendingRoster_;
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
    std::uint64_t kitSequence_ = 0;
    std::uint8_t seat_ = 0;
    std::array<SlotSkins, roomCapacity> roomSkins_{};
    bool skinsSynced_ = false;
    std::uint64_t skinsSeqMin_ = 0;
    std::uint32_t readyLoad_ = 0;
    DuelControl mapLoadResult_ = DuelControl::none;
    std::deque<PredictedMove> pending_;
    PlayerState predicted_;
    sim::Vec3 correction_{};
    double correctionTau_ = correctionBaseSmoothingSeconds;
    bool spawned_ = false;
    std::uint64_t corrections_ = 0;
    bool remoteSmoothing_ = false;
    bool adaptiveBuffer_ = false;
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
