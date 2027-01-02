#pragma once

// Global in-game scoreboard model and access policy. Shared by the frame loop,
// the online and drill sessions and the HUD renderer.

#include "av/sim/abilities.hpp"
#include "combat_report.hpp"
#include "duel_scoreboard.hpp"
#include "player_rank_poll.hpp"
#include "name_gradient.hpp"
#include "scroll_input.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aimval {

enum class ScoreboardMode : std::uint8_t { hidden, drill, arena, duel, pvp };
enum class ScoreboardTeamTone : std::uint8_t { ally, enemy, neutral };

[[nodiscard]] constexpr ScoreboardTeamTone free_for_all_scoreboard_tone(bool self) noexcept
{
    return self ? ScoreboardTeamTone::ally : ScoreboardTeamTone::enemy;
}

[[nodiscard]] inline std::string scoreboard_weapon_name(std::string_view id)
{
    if (id == "tourdeforce") return "Tour De Force";
    return combat_display_name(id);
}

[[nodiscard]] constexpr ScoreboardMode scoreboard_mode_for(
    bool has_drill, bool online, bool in_arena, bool has_duel_state, bool pvp_mode) noexcept
{
    if (has_drill) return ScoreboardMode::drill;
    if (!online) return ScoreboardMode::hidden;
    if (in_arena) return ScoreboardMode::arena;
    if (has_duel_state) return ScoreboardMode::duel;
    if (pvp_mode) return ScoreboardMode::pvp;
    return ScoreboardMode::hidden;
}

[[nodiscard]] inline bool scoreboard_bind_down(const nlohmann::json& binds, int wheel, auto down,
                                               int hwheel = 0, std::span<const int> wheel_runs = {})
{
    const auto slots = binds.find("scoreboard");
    return slots != binds.end() && std::ranges::any_of(*slots, [&](const auto& slot) {
        const auto key = slot.template get<unsigned>();
        if (key >= wheel_up_key) {
            return key == hwheel_key(hwheel) || key == wheel_key(wheel) ||
                std::ranges::any_of(wheel_runs, [key](int run) { return key == wheel_key(run); });
        }
        return key != 0 && down(key);
    });
}

[[nodiscard]] constexpr bool scoreboard_visible(
    ScoreboardMode mode, bool focused, bool bind_held, bool capture_requested,
    bool ui_overlay_open, bool dismissed) noexcept
{
    if (mode == ScoreboardMode::hidden || ui_overlay_open || dismissed) return false;
    if (capture_requested) return true;
    return focused && bind_held;
}

// The arena roster uses keyboard navigation and watch hotkeys while held, so combat
// keys stay suppressed there; mouse look stays live in every scoreboard mode.
[[nodiscard]] constexpr bool scoreboard_suppresses_combat(
    ScoreboardMode mode, bool visible, bool has_arena_roster) noexcept
{
    return visible && mode == ScoreboardMode::arena && has_arena_roster;
}

struct ScoreboardStats {
    std::uint64_t kills{}, deaths{}, assists{}, hits{}, headshots{};
};

struct ScoreboardRow {
    std::string name;
    std::string agent;
    int agent_color{-1};
    std::string status;
    std::string loadout;
    std::string ping{"-"};
    std::string stat{"-"};
    int kills{-1}, deaths{-1}, assists{-1};
    int armor{-1};
    std::uint64_t hits{}, headshots{};
    bool self{}, selected{}, alive{true};
    std::uint64_t session{};
    std::uint8_t rank{no_player_rank};
    NameGradient name_gradient{};
    std::optional<ScoreboardTeamTone> tone;
};

[[nodiscard]] inline bool scoreboard_row_precedes(const ScoreboardRow& a, const ScoreboardRow& b)
{
    if (a.kills != b.kills) return a.kills > b.kills;
    if (a.deaths != b.deaths) return a.deaths < b.deaths;
    return a.name < b.name;
}

[[nodiscard]] inline int scoreboard_selection_index(const auto& rows, std::uint64_t session, int fallback)
{
    const auto found = std::ranges::find(rows, session, [](const auto& row) { return row.session; });
    if (found != rows.end()) return static_cast<int>(found - rows.begin());
    return std::clamp(fallback, 0, std::max(0, static_cast<int>(rows.size()) - 1));
}

[[nodiscard]] inline std::string scoreboard_ping_text(std::optional<double> rtt)
{
    return rtt ? std::format("{:.0f} ms", *rtt) : std::string("-");
}

[[nodiscard]] inline ScoreboardRow make_scoreboard_row(std::uint64_t session, std::string name,
    std::string agent, int color, std::optional<double> ping, const PlayerRankPoll& ranks)
{
    ScoreboardRow row;
    row.session = session;
    row.name = std::move(name);
    row.agent = std::move(agent);
    row.agent_color = color;
    row.ping = scoreboard_ping_text(ping);
    if (session) {
        if (const auto rank = ranks.find(session); rank != ranks.end()) row.rank = rank->second;
    }
    return row;
}

struct ScoreboardHits {
    struct Name {
        float left, top, right, bottom;
        std::uint64_t session;
        std::string label;
    };
    std::mutex mutex;
    std::vector<Name> names;
    float offset_x{}, offset_y{};

    std::optional<Name> right_click(bool pressed, float x, float y)
    {
        if (!pressed) return {};
        std::scoped_lock lock(mutex);
        x -= offset_x;
        y -= offset_y;
        for (const auto& name : names)
            if (x >= name.left && x < name.right && y >= name.top && y < name.bottom)
                return name;
        return {};
    }
};

struct ScoreboardCursor {
    bool reacquire{};

    static bool active(bool visible, bool focused, bool escape, bool was_open, bool middle_pressed)
    {
        return visible && focused && !escape && (was_open != middle_pressed);
    }

    bool suppress(bool was_open, bool open, bool capturing, bool capture_enabled = true)
    {
        if (!capture_enabled) {
            reacquire = false;
            return was_open || open;
        }
        if (was_open && !open) reacquire = true;
        if (was_open || open) return true;
        if (!reacquire) return false;
        if (capturing) reacquire = false;
        return true;
    }

    bool capture(bool requested, bool open, bool buttons_released) const
    {
        return requested && !open && (!reacquire || buttons_released);
    }
};

struct ScoreboardPointer {
    struct Point { int x, y; };
    std::optional<Point> left, right;
    bool middle{}, escape{}, interrupted{};

    void press(std::optional<Point>& button, Point point)
    {
        if (!interrupted && !button) button = point;
    }

    void interrupt()
    {
        *this = {};
        interrupted = true;
    }
};

struct ScoreboardTeam {
    std::string name;
    ScoreboardTeamTone tone{ScoreboardTeamTone::enemy};
    int score{-1};
    std::vector<ScoreboardRow> rows;
};

struct ScoreboardInfo {
    std::string label, value;
};

struct ScoreboardHud {
    ScoreboardMode mode{ScoreboardMode::hidden};
    std::string stat_label;
    std::string footer;
    std::vector<ScoreboardTeam> teams;
    std::vector<ScoreboardInfo> info;
    std::shared_ptr<ScoreboardHits> hits;
    float offset_x{}, offset_y{};
    std::optional<ScoreboardPointer::Point> pointer;

    [[nodiscard]] bool empty() const noexcept { return teams.empty() && info.empty(); }
};

[[nodiscard]] inline std::string deathmatch_actor_name(
    std::uint64_t id, bool bot, std::string_view server_name = {})
{
    if (!server_name.empty()) return std::string(server_name);
    return bot ? std::format("Bot {}", UINT64_MAX - id + 1) :
        std::format("Player {:04X}", id & 0xffff);
}

[[nodiscard]] inline std::string scoreboard_hs_text(const ScoreboardStats& stats)
{
    if (!stats.hits) return "0%";
    return std::format("{:.0f}%",
        100.0 * static_cast<double>(stats.headshots) / static_cast<double>(stats.hits));
}

[[nodiscard]] inline std::string scoreboard_score_text(double score)
{
    if (std::abs(score - std::round(score)) < .05) return std::format("{:.0f}", score);
    return std::format("{:.1f}", score);
}

[[nodiscard]] inline std::string scoreboard_agent_name(
    av::sim::AgentId id, std::string_view fallback = "kayo")
{
    if (id == av::sim::AgentId::none) return std::string(fallback);
    return std::string(av::sim::agent_name(id));
}

struct DuelScoreboardInput {
    std::array<std::string, 2> names{"Player", "Opponent"};
    std::array<std::string, 2> agents{"kayo", "kayo"};
    std::array<int, 2> agent_colors{-1, -1};
    std::array<std::string, 2> loadouts{"-", "-"};
    std::array<std::optional<double>, 2> ping{};
    std::array<std::uint64_t, 2> sessions{};
    std::array<ScoreboardStats, 2> stats{};
    std::array<int, 2> team_scores{-1, -1};
    std::array<int, 2> armor{-1, -1};
    std::array<bool, 2> alive{true, true};
    ScoreboardMode mode{ScoreboardMode::duel};
};

[[nodiscard]] inline ScoreboardHud make_duel_scoreboard(
    const DuelScoreboardInput& in, const PlayerRankPoll& ranks = {})
{
    ScoreboardHud hud;
    hud.mode = in.mode;
    hud.stat_label = "HS %";
    const auto row = [&](std::size_t i, bool self) {
        auto out = make_scoreboard_row(in.sessions[i], in.names[i], in.agents[i],
                                       in.agent_colors[i], in.ping[i], ranks);
        out.loadout = in.loadouts[i];
        out.kills = static_cast<int>(in.stats[i].kills);
        out.deaths = static_cast<int>(in.stats[i].deaths);
        out.assists = static_cast<int>(in.stats[i].assists);
        out.armor = in.armor[i];
        out.hits = in.stats[i].hits;
        out.headshots = in.stats[i].headshots;
        out.stat = scoreboard_hs_text(in.stats[i]);
        out.self = self;
        out.alive = in.alive[i];
        return out;
    };
    ScoreboardTeam allies;
    allies.name = "Allies";
    allies.tone = ScoreboardTeamTone::ally;
    allies.score = in.team_scores[0];
    allies.rows.push_back(row(0, true));
    ScoreboardTeam enemies;
    enemies.name = "Enemies";
    enemies.tone = ScoreboardTeamTone::enemy;
    enemies.score = in.team_scores[1];
    enemies.rows.push_back(row(1, false));
    hud.teams.push_back(std::move(allies));
    hud.teams.push_back(std::move(enemies));
    if (scoreboard_row_precedes(hud.teams[1].rows.front(), hud.teams[0].rows.front()))
        std::swap(hud.teams[0], hud.teams[1]);
    return hud;
}

struct DrillBotRow {
    std::string name;
    bool alive{true};
    std::string agent{"bot"};
};

struct DrillScoreboardInput {
    std::string player_name{"Player"};
    std::string agent{"jett"};
    int agent_color{-1};
    std::string weapon{"-"};
    int armor{-1};
    std::string drill_name{"Drill"};
    std::string rank{"Unranked"};
    std::string map{"Empty arena"};
    ScoreboardStats stats{};
    double score{};
    double time{};
    std::uint64_t targets{};
    std::optional<std::uint64_t> targets_total{};
    std::uint64_t expired{};
    std::uint64_t shots{};
    std::vector<DrillBotRow> bots;
};

[[nodiscard]] inline ScoreboardHud make_drill_scoreboard(const DrillScoreboardInput& in)
{
    ScoreboardHud hud;
    hud.mode = ScoreboardMode::drill;
    hud.stat_label = "Score";
    ScoreboardTeam practice;
    practice.name = "Practice";
    practice.tone = ScoreboardTeamTone::ally;
    ScoreboardRow player;
    player.name = in.player_name;
    player.agent = in.agent;
    player.agent_color = in.agent_color;
    player.loadout = in.weapon;
    player.ping = "Local";
    player.kills = static_cast<int>(in.stats.kills);
    player.deaths = static_cast<int>(in.stats.deaths);
    player.assists = static_cast<int>(in.stats.assists);
    player.armor = in.armor;
    player.hits = in.stats.hits;
    player.headshots = in.stats.headshots;
    player.stat = scoreboard_score_text(in.score);
    player.self = true;
    practice.rows.push_back(std::move(player));
    hud.teams.push_back(std::move(practice));

    ScoreboardTeam bots;
    bots.name = "Bots";
    bots.tone = ScoreboardTeamTone::enemy;
    for (const auto& bot : in.bots) {
        ScoreboardRow row;
        row.name = bot.name;
        row.agent = bot.agent;
        row.loadout = bot.alive ? "Alive" : "Down";
        row.alive = bot.alive;
        bots.rows.push_back(std::move(row));
    }
    if (bots.rows.empty()) {
        ScoreboardRow row;
        row.name = "Bots";
        row.agent = "bot";
        row.loadout = "None";
        row.alive = false;
        bots.rows.push_back(std::move(row));
    }
    std::ranges::stable_sort(bots.rows, scoreboard_row_precedes);
    if (bots.rows.size() > 5) bots.rows.resize(5);
    hud.teams.push_back(std::move(bots));

    hud.info.push_back({"Drill", in.drill_name});
    hud.info.push_back({"Rank", in.rank});
    hud.info.push_back({"Map", in.map});
    hud.info.push_back({"Time", std::format("{:.1f} s", in.time)});
    if (in.targets_total) {
        hud.info.push_back({"Targets", in.expired
            ? std::format("{} / {}  ({} expired)", in.targets, *in.targets_total, in.expired)
            : std::format("{} / {}", in.targets, *in.targets_total)});
    } else {
        hud.info.push_back({"Targets", std::format("{}", in.targets)});
    }
    hud.info.push_back({"Accuracy", in.shots
        ? std::format("{:.0f}%  ({} headshots)", 100.0 * static_cast<double>(in.stats.hits) /
            static_cast<double>(in.shots), in.stats.headshots)
        : std::format("0%  ({} headshots)", in.stats.headshots)});
    std::uint64_t alive_bots = 0;
    for (const auto& bot : in.bots) alive_bots += bot.alive ? 1 : 0;
    hud.info.push_back({"Bots", in.bots.empty() ? std::string("None") :
        std::format("{} alive / {}", alive_bots, in.bots.size())});
    return hud;
}

} // namespace aimval
