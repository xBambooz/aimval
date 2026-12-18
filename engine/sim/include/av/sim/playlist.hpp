#pragma once

#include "av/sim/lobby_data.hpp"
#include <nlohmann/json_fwd.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace av::sim {

[[nodiscard]] inline double playlist_remaining(std::chrono::steady_clock::time_point deadline,
    std::chrono::steady_clock::time_point now, bool replay_open, std::chrono::steady_clock::time_point opened)
{
    return std::chrono::duration<double>(deadline - (replay_open ? opened : now)).count();
}

inline void playlist_resume(std::chrono::steady_clock::time_point& deadline,
    std::chrono::steady_clock::time_point opened, std::chrono::steady_clock::time_point now)
{
    deadline += now - opened;
}

[[nodiscard]] inline double playlist_countdown_progress(double remaining_seconds)
{
    return std::clamp(remaining_seconds / 5.0, 0.0, 1.0);
}

[[nodiscard]] inline std::string playlist_plural(int count, std::string_view word)
{
    return std::format("{} {}{}", count, word, count == 1 ? "" : "s");
}

struct PlaylistItem {
    std::string code;
    int rounds = 1;
    int secs = 0; // Zero follows the drill's current lobby pick.
    bool operator==(const PlaylistItem&) const = default;
};

// The scene's original duration can sit between the standard lobby presets.
struct PlaylistLength {
    int base;
    int current;
    int shorter;
    int longer;
};

[[nodiscard]] std::optional<PlaylistLength> playlist_length(
    double scene_seconds, int lobby_seconds, int row_seconds);
[[nodiscard]] std::optional<DrillTweaks> playlist_tweaks(
    std::optional<DrillTweaks> lobby, double scene_seconds, int row_seconds);

struct Playlist {
    std::string id;
    std::string name;
    std::vector<PlaylistItem> items;
    bool autoNext = true;
    bool shuffle = false;
    bool operator==(const Playlist&) const = default;
};

[[nodiscard]] std::optional<Playlist> coach_playlist(const std::vector<Playlist>& existing,
    std::string_view coach, const std::vector<std::string>& codes);

// A run owns the labels, order and scoring rules that were in effect at start.
// The same drill can occur more than once, even with different round counts.
struct PlaylistRunItem {
    std::string code;
    std::string name;
    bool timed{};
    int rounds{}; // Unknown in older history files.
    bool skipped{};
    std::vector<std::optional<double>> scores; // A null is an attempt without a score.
    [[nodiscard]] std::optional<double> best() const;
};

struct PlaylistRun {
    std::string name;
    std::int64_t at{}; // Unix milliseconds
    std::int64_t secs{};
    std::vector<PlaylistRunItem> items;
    [[nodiscard]] std::optional<double> total() const;
    [[nodiscard]] bool partial() const;
};

using PlaylistHistory = std::map<std::string, std::vector<PlaylistRun>>;
[[nodiscard]] PlaylistHistory playlist_history(const nlohmann::json& runs);
[[nodiscard]] nlohmann::json playlist_run_json(const std::string& pid, const PlaylistRun& run);

[[nodiscard]] std::vector<Playlist> load_playlists(const std::filesystem::path& file);
void save_playlists(const std::filesystem::path& file, const std::vector<Playlist>& playlists);
[[nodiscard]] std::string playlist_share_code(const Playlist& playlist);
[[nodiscard]] std::optional<Playlist> decode_playlist_share_code(std::string_view code);
[[nodiscard]] int playlist_minutes(const Playlist& playlist);
[[nodiscard]] int playlist_minutes(const Playlist& playlist,
    const std::map<std::string, LobbyDrillEntry>& catalog, const DrillTweaksMap& tweaks);
[[nodiscard]] std::optional<double> playlist_best(const std::vector<DrillHistory::RunSummary>& runs,
                                                  const std::vector<std::string>& codes, bool timed);
struct PlaylistScore {
    std::optional<double> priorBest;
    std::optional<double> value;
};

// The first code is the queued version. Others contribute to the group record.
[[nodiscard]] std::optional<PlaylistScore> playlist_record_result(
    std::vector<DrillHistory::RunSummary>& runs, const std::vector<std::string>& codes,
    bool timed, const DrillHistory::RunSummary& saved);
[[nodiscard]] std::vector<PlaylistItem> playlist_queue(const Playlist& playlist, std::mt19937& random);
[[nodiscard]] bool playlist_advance(const std::vector<PlaylistItem>& queue, std::size_t& index, int& round);

} // namespace av::sim
