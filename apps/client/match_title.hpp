#pragma once

#include <optional>
#include <string>

namespace aimval {

enum class MatchTitleKind {
    none, spectator, reconnecting, loading_results, connection_lost, connecting,
    challenge_received, challenge_sent, duels, waiting, afk, loading_map, respawning,
    spawn_protection, resuming, paused, map_failed, map_queued, flag, skip_vote,
    buy_refused, covers_drop, duel, waves_cleared, next_group, first_wave,
    next_wave, wave
};

struct MatchTitle {
    MatchTitleKind kind{};
    std::string title;
    std::string detail;

    [[nodiscard]] bool empty() const { return kind == MatchTitleKind::none; }
};

struct MatchTitleTime {
    double intro{};
    std::optional<double> outro;
};

class MatchTitleTimeline {
public:
    static constexpr double intro_seconds = 20002. / 60000.;
    static constexpr double outro_seconds = 20002. / 60000.;

    [[nodiscard]] std::optional<MatchTitleTime> update(const MatchTitle& next, double now)
    {
        if (now < last_update_) *this = {};
        const bool gap = now - last_update_ > 1.;
        last_update_ = now;
        if (!next.empty()) {
            if (exit_ || next.kind != current_.kind) started_ = now;
            exit_.reset();
            current_ = next;
            return MatchTitleTime{now - started_, {}};
        }
        if (current_.empty()) return {};
        if (gap) {
            current_ = {};
            return {};
        }
        if (!exit_) exit_ = now;
        const double outro = now - *exit_;
        if (outro >= outro_seconds) {
            current_ = {};
            return {};
        }
        return MatchTitleTime{now - started_, outro};
    }

    [[nodiscard]] const MatchTitle& current() const { return current_; }

private:
    MatchTitle current_;
    std::optional<double> exit_;
    double started_{};
    double last_update_{};
};

} // namespace aimval
