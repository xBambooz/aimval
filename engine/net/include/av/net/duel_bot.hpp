#pragma once

#include "av/net/client.hpp"
#include "av/net/simulation.hpp"
#include "av/net/smokes.hpp"

#include <array>
#include <optional>
#include <deque>
#include <filesystem>
#include <random>

namespace av::net {

[[nodiscard]] bool duel_bot_rank(std::string_view rank);

struct BotProfile {
    struct Range {
        double mean, spread;
    };
    Range reaction, overshoot, brake;
    double flickBase, flickAngle, overshootChance;
    double tracking, firstAccuracy, crouch, jiggle, preAim;
    double strafe;
    Range strafeTime, crouchHold;
    int spray;
    double headBelowEye, waypointTolerance, defenderHold, jiggleTime, jiggleOut;
    double jiggleOutFraction, jiggleBackFraction, shotInterval, burstRecovery;
    SmokeTable smokes{};
    double headshotBenchmark = 0.2, headAimChance = 0.25;
    double tapShare = 0.05, burstShare = 0.4, deadzoneChance = 0;
    double movingShotChance = 0;
    double visualLagSeconds = 0.10, predictionSeconds = 0.025;
    double trackingTurnDegreesPerSecond = 240;
    double verificationSeconds = 0.035, verificationToleranceDegrees = 0.8;
    // Human outcome quantiles (p10, p25, p50, p75, p90), in seconds.
    std::optional<std::array<double, 5>> sightToShotSeconds;
    double duelFirstHitTarget = 0, duelLandedHeadTarget = 0;
    [[nodiscard]] double contact_shot_target(double draw) const;
    [[nodiscard]] double opening_reaction(double draw) const;
    [[nodiscard]] bool verified_shot(double angularErrorDegrees, double elapsedSeconds, double distance) const;
    // Shares describe bullets, not trigger pulls; convert to per-group weights.
    [[nodiscard]] int firing_group(double distance, double choice, double length) const;

    [[nodiscard]] static BotProfile load(const std::filesystem::path& path, std::string_view rank);
};

// A short history of *visible* observations, sampled on the bot's local tick clock.
struct BotObservation {
    Tick tick = 0;
    sim::Vec3 feet{}, eye{}, velocity{};
};

class BotVisualTrack {
public:
    void clear() { history_.clear(); }
    void observe(BotObservation sample);
    [[nodiscard]] BotObservation perceived(Tick now, Tick delay, double predictionSeconds) const;
    [[nodiscard]] bool empty() const { return history_.empty(); }

private:
    std::deque<BotObservation> history_;
};

[[nodiscard]] sim::ViewAngles bot_track_toward(sim::ViewAngles current,
    sim::ViewAngles desired, double maxRadians);

// Probe ground-supported capsule travel without mutating the live player.
[[nodiscard]] std::optional<sim::Vec3> bot_recovery_step(
    const sim::CollisionWorld& collision, const sim::Capsule& capsule,
    sim::Vec3 feet, sim::Vec3 preferred, std::span<const sim::Vec3> recent);

// Select an open edge near a planned angle; never uses opponent state.
[[nodiscard]] double bot_clear_yaw(const sim::CollisionWorld* collision, sim::Vec3 eye,
    double anchor, double sweep);

// Where an unsighted bot pre-aims, from the scene hint alone: a holding bot
// watches the enemy's peek point, a swinging bot checks the enemy spawn.
[[nodiscard]] sim::Vec3 bot_prefire_target(const DuelBotHint& hint, bool holding);

// Per-round memory after the bot has seen its opponent. Reset every round.
enum class BotRepeek : std::uint8_t { hold, wide, shortBack, shortOut, push, hunt };

class DuelBot {
public:
    DuelBot(BotProfile profile, std::uint32_t seed);
    void set_skins(SlotSkins skins) { skins_ = std::move(skins); }
    [[nodiscard]] const SlotSkins& skins() const { return skins_; }
    [[nodiscard]] sim::PlayerInput input(const Client& client, Tick now,
                                         const sim::ProjectileWorld* world = nullptr,
                                         const sim::CollisionWorld* collision = nullptr,
                                         const DuelBotHint* hint = nullptr);
    [[nodiscard]] BotRepeek repeek_mode() const { return repeek_; }
    [[nodiscard]] int repeek_count() const { return repeeks_; }
    [[nodiscard]] bool remembers_enemy() const { return sawEnemy_; }

private:
    [[nodiscard]] double uniform();
    [[nodiscard]] double sample(BotProfile::Range range);
    void move_toward(sim::PlayerInput& input, sim::Vec3 delta, double yaw) const;
    void start_repeek(Tick now);
    [[nodiscard]] sim::Vec3 repeek_goal(sim::Vec3 position, Tick now);

    BotProfile profile_;
    BotVisualTrack visualTrack_;
    std::mt19937 random_;
    SlotSkins skins_{};
    std::uint32_t round_ = 0, mapGeneration_ = 0;
    sim::Vec3 spawn_{}, peekGoal_{}, lastSeen_{};
    sim::ViewAngles aim_{}, flickFrom_{};
    Tick fightStart_ = 0, seen_ = 0, reaction_ = 0, brake_ = 0, ready_ = 0, nextBurst_ = 0;
    Tick crouchUntil_ = 0, strafeUntil_ = 0;
    int spray_ = 0, groupLength_ = 0, strafeDirection_ = 0;
    bool headAim_ = true, deadzone_ = false, movingShot_ = false;
    sim::Vec3 searchAnchor_{}, progressPosition_{}, recoveryGoal_{};
    std::array<sim::Vec3, 6> recentRecovery_{};
    std::size_t recentCount_ = 0, recentCursor_ = 0;
    double spawnYaw_ = 0, clearYaw_ = 0, clearPitch_ = 0;
    Tick nextClear_ = 0;
    bool recoveryValid_ = false;
    Tick progressTick_ = 0, searchUntil_ = 0;
    int searchDirection_ = 0;
    bool searching_ = false;
    double overshoot_ = 0, miss_ = 0, peekDistance_ = 0;
    double preAimYaw_ = 0, preAimPitch_ = 0;
    bool fighting_ = false, tracking_ = false, jiggle_ = false;
    bool sawEnemy_ = false;
    std::optional<DuelBotHint> hint_;
    // Memory of the last contact this round: where the bot stood when it lost
    // sight, where it was hidden before that contact, and the re-peek plan.
    sim::Vec3 coverSpot_{}, contactSpot_{}, repeekGoal_{};
    // Set once the bot has walked its peek turn point, when the peek needs a turn.
    bool turnReached_ = false;
    // Hidden positions sampled every 0.1 s; the cover spot is picked from these.
    std::array<sim::Vec3, 8> hiddenTrail_{};
    std::size_t hiddenCount_ = 0, hiddenCursor_ = 0;
    Tick nextTrail_ = 0;
    BotRepeek repeek_ = BotRepeek::hold, lastRepeek_ = BotRepeek::hold;
    Tick repeekUntil_ = 0, repeekDeadline_ = 0;
    int repeeks_ = 0;
    bool lostSight_ = false;
};

} // namespace av::net
