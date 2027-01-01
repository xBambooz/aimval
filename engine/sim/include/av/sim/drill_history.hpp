#pragma once

#include "av/sim/drill_round.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;

namespace av::sim {

enum class DuelOutcome : std::uint8_t { timeout, elimination, skipped, abandoned, trade };

[[nodiscard]] std::string_view duel_outcome_name(DuelOutcome outcome);

struct DuelStats {
    std::int64_t scenes{}, won{};
    std::optional<double> reactionMs, timeToKillMs;
    std::optional<double> firstShotAccuracy, counterStrafeRate; // Fractions from 0 to 1.
};

struct DuelSceneInput {
    std::string session, map, opponent, sceneId;
    std::uint32_t mapGeneration{}, scene{};
    bool bot{}, won{}, skipped{};
    DuelOutcome outcome = DuelOutcome::timeout;
    std::int64_t damageDealt{}, damageTaken{}; // Hundredths of a health point.
    std::array<std::int64_t, 3> hits{}; // Head, body and legs.
    std::optional<double> reactionMs, timeToKillMs;
    // The opponent's reaction in the same scene. Kept in memory for the summary only.
    std::optional<double> opponentReactionMs;
    std::optional<bool> firstShotHit, counterStrafe;
};

struct DuelSceneRecord : DuelSceneInput {
    std::string playedAt;
};

// Median of the samples left after dropping outliers. Fewer than four samples keep everything.
// A sample is an outlier when it lies more than max(1.5 * IQR, 25 ms) outside the quartiles.
struct RobustReaction {
    std::optional<double> medianMs;
    std::size_t used{}, dropped{};
};
[[nodiscard]] RobustReaction robust_reaction(std::vector<double> samplesMs);

struct DuelSessionSummary {
    std::string session, map, opponent;
    std::int64_t scenes{}, wins{}, losses{}, draws{}, skipped{}, abandoned{};
    std::int64_t damageDealt{}, damageTaken{};
    std::array<std::int64_t, 3> hits{};
    std::optional<double> reactionMs, timeToKillMs, firstShotAccuracy, counterStrafeRate;
    RobustReaction ownReaction, opponentReaction; // Outliers removed, see robust_reaction.
    std::vector<DuelSceneRecord> rounds;
};

[[nodiscard]] DuelSessionSummary summarize_duel_session(std::string_view session,
                                                       std::vector<DuelSceneRecord> rows);

class DrillHistory {
public:
    // An empty directory uses %APPDATA%/AimVal on Windows.
    explicit DrillHistory(std::filesystem::path directory = {});
    ~DrillHistory();
    DrillHistory(const DrillHistory&) = delete;
    DrillHistory& operator=(const DrillHistory&) = delete;

    void append(std::string_view drillId, const DrillResult& result);
    [[nodiscard]] std::optional<DrillResult> record(std::string_view drillId,
                                                    std::string_view rank) const;
    // Read all result badges in one query, without loading per-shot error logs.
    // Timed drills count completed clears only, just like RunSummary::value.
    [[nodiscard]] std::map<std::string, double, std::less<>> rank_bests(
        std::string_view drillId, bool timed = false) const;
    struct RunSummary {
        std::int64_t id{};
        std::string drill;
        std::string rank;
        double score{};
        double time{};
        std::string playedAt;
        std::string endReason;

        // A failed timed attempt is still a play, but never a personal best.
        [[nodiscard]] std::optional<double> value(bool timed) const;
    };
    [[nodiscard]] std::vector<RunSummary> drill_runs(std::string_view drillId,
                                                     std::size_t limit = 20) const;
    [[nodiscard]] std::optional<RunSummary> best_run(std::string_view drillId) const;
    [[nodiscard]] std::vector<RunSummary> all_runs() const;
    void append_duel(const DuelSceneInput& round);
    void append_duels(std::span<const DuelSceneInput> rounds);
    [[nodiscard]] std::array<DuelStats, 2> duel_stats() const;
    // Most recent scenes across every session and map generation.
    [[nodiscard]] std::vector<DuelSceneRecord> duel_history(std::size_t limit = 8) const;
    // One row per scene already recorded for the session, newest generation included.
    [[nodiscard]] std::optional<DuelSessionSummary> duel_session(std::string_view session) const;

private:
    sqlite3* db_ = nullptr;
};

} // namespace av::sim
