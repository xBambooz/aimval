#include "av/sim/playlist.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <unordered_set>

namespace av::sim {
namespace {
using nlohmann::json;
constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

bool valid_code(std::string_view code)
{
    return code.size() >= 4 && code.size() <= 40 &&
        std::ranges::all_of(code, [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '_' || c == '-';
        });
}

std::string encode64(std::string_view data)
{
    std::string out;
    unsigned bits = 0;
    int count = 0;
    for (unsigned char c : data) {
        bits = (bits << 8) | c;
        count += 8;
        while (count >= 6) {
            count -= 6;
            out += alphabet[(bits >> count) & 63];
        }
    }
    if (count) out += alphabet[(bits << (6 - count)) & 63];
    while (out.size() % 4) out += '=';
    return out;
}

std::optional<std::string> decode64(std::string_view data)
{
    if (data.size() % 4 == 1) return std::nullopt;
    std::string out;
    unsigned bits = 0;
    int count = 0;
    bool padding = false;
    for (char c : data) {
        if (c == '=') { padding = true; continue; }
        if (padding) return std::nullopt;
        const auto digit = alphabet.find(c);
        if (digit == alphabet.npos) return std::nullopt;
        bits = (bits << 6) | static_cast<unsigned>(digit);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out += static_cast<char>((bits >> count) & 255);
        }
    }
    return out;
}

int read_rounds(const json& value)
{
    if (!value.is_number_integer()) return 1;
    return static_cast<int>(std::clamp(value.get<double>(), 1.0, 9.0));
}

int read_seconds(const json& value)
{
    if (!value.is_number_integer()) return 0;
    const double seconds = value.get<double>();
    return seconds > 0 && seconds <= max_hours_round_seconds ? static_cast<int>(seconds) : 0;
}

bool valid_score(double value, bool timed)
{
    // Point values are rounded to signed integers in the score display.
    return std::isfinite(value) && (!timed || value >= 0) &&
        std::abs(value) < static_cast<double>(std::numeric_limits<std::int64_t>::max());
}

std::string history_text(const json& obj, const char* key)
{
    const auto it = obj.find(key);
    return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

std::int64_t history_number(const json& obj, const char* key)
{
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_number_integer()) return 0;
    if (it->is_number_unsigned() && it->get<std::uint64_t>() > std::numeric_limits<std::int64_t>::max())
        return 0;
    return std::max<std::int64_t>(it->get<std::int64_t>(), 0);
}

json items_json(const std::vector<PlaylistItem>& items)
{
    auto result = json::array();
    for (const auto& item : items) {
        result.push_back({{"code", item.code}, {"rounds", item.rounds}});
        if (item.secs > 0) result.back()["secs"] = item.secs;
    }
    return result;
}
}

std::optional<Playlist> coach_playlist(const std::vector<Playlist>& existing,
    std::string_view coach, const std::vector<std::string>& codes)
{
    if (coach.empty() || codes.empty()) return std::nullopt;
    try { (void)json(std::string(coach)).dump(); }
    catch (const std::exception&) { return std::nullopt; }
    Playlist result;
    std::unordered_set<std::string> seen;
    for (const auto& code : codes) {
        if (!valid_code(code)) return std::nullopt;
        if (seen.insert(code).second) result.items.push_back({code, 1});
    }
    const std::string base = std::string(coach) + " picks";
    const auto truncate = [](std::string_view text, std::size_t limit) {
        std::size_t pos = 0, chars = 0;
        while (pos < text.size() && chars++ < limit) {
            const auto c = static_cast<unsigned char>(text[pos]);
            pos += c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        }
        return std::string(text.substr(0, pos));
    };
    for (std::size_t n = 1;; ++n) {
        const auto suffix = n == 1 ? std::string{} : " (" + std::to_string(n) + ")";
        result.name = truncate(base, 40 - suffix.size()) + suffix;
        const auto found = std::ranges::find(existing, result.name, &Playlist::name);
        if (found == existing.end()) break;
        if (found->items == result.items && found->autoNext && !found->shuffle) return *found;
    }
    for (std::size_t n = 1;; ++n) {
        result.id = "coach_" + std::to_string(n);
        if (std::ranges::find(existing, result.id, &Playlist::id) == existing.end()) break;
    }
    return result;
}

std::optional<PlaylistLength> playlist_length(double scene_seconds, int lobby_seconds, int row_seconds)
{
    if (!std::isfinite(scene_seconds) || scene_seconds < 0.5 || scene_seconds > max_hours_round_seconds)
        return std::nullopt;
    const int original = static_cast<int>(std::lround(scene_seconds));
    const auto& choices = lobby_round_lengths;
    const auto preset = [&](int value) { return std::ranges::find(choices, value) != choices.end(); };
    const int base = preset(lobby_seconds) ? lobby_seconds : original;
    const int current = row_seconds == original || preset(row_seconds) ? row_seconds : base;
    int shorter = current;
    int longer = current;
    const auto consider = [&](int value) {
        if (value < current && (shorter == current || value > shorter)) shorter = value;
        if (value > current && (longer == current || value < longer)) longer = value;
    };
    consider(original);
    for (const int value : choices) consider(value);
    return PlaylistLength{base, current, shorter, longer};
}

std::optional<DrillTweaks> playlist_tweaks(
    std::optional<DrillTweaks> lobby, double scene_seconds, int row_seconds)
{
    const auto length = playlist_length(scene_seconds, lobby ? lobby->seconds : 0, row_seconds);
    if (!length || length->current == length->base) return lobby;
    if (!lobby) lobby.emplace();
    // Zero asks apply_drill_tweaks to retain the scene's own duration, even for
    // a nonstandard default when the lobby picked a different preset.
    lobby->seconds = length->current == std::lround(scene_seconds) ? 0 : length->current;
    return lobby;
}

std::vector<Playlist> load_playlists(const std::filesystem::path& file)
{
    std::vector<Playlist> result;
    try {
        std::ifstream in(file, std::ios::binary);
        const auto all = json::parse(in);
        if (!all.is_array()) throw std::runtime_error("Invalid playlist file");
        for (const auto& p : all) {
            if (!p.is_object()) continue;
            Playlist list;
            list.id = p.value("id", std::string{});
            list.name = p.value("name", std::string{});
            if (list.id.empty() || list.id.size() > 40 ||
                !std::ranges::all_of(list.id, [](unsigned char c) {
                    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || c == '_' || c == '-';
                })) continue;
            if (p.contains("opts") && p["opts"].is_object()) {
                list.autoNext = p["opts"].value("auto", true);
                list.shuffle = p["opts"].value("shuffle", false);
            }
            if (p.contains("items") && p["items"].is_array()) {
                for (const auto& item : p["items"]) {
                    if (!item.is_object()) continue;
                    if (!item.contains("code") || !item["code"].is_string()) continue;
                    auto code = item["code"].get<std::string>();
                    if (valid_code(code)) list.items.push_back({std::move(code),
                        item.contains("rounds") ? read_rounds(item["rounds"]) : 1,
                        item.contains("secs") ? read_seconds(item["secs"]) : 0});
                }
            }
            result.push_back(std::move(list));
        }
    } catch (const std::exception&) {
        if (std::filesystem::exists(file)) throw;
        return {};
    }
    return result;
}

void save_playlists(const std::filesystem::path& file, const std::vector<Playlist>& playlists)
{
    auto all = json::array();
    for (const auto& p : playlists) {
        all.push_back({{"id", p.id}, {"name", p.name}, {"items", items_json(p.items)},
                       {"opts", {{"auto", p.autoNext}, {"shuffle", p.shuffle}}}});
    }
    std::filesystem::create_directories(file.parent_path());
    auto temp = file;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << all.dump(2) << '\n';
        out.close();
        if (!out) throw std::runtime_error("Cannot write playlists");
    }
    // std::filesystem::rename replaces an existing file, which keeps engine/sim free of platform headers.
    std::filesystem::rename(temp, file);
}

std::string playlist_share_code(const Playlist& playlist)
{
    auto items = json::array();
    for (const auto& item : playlist.items) {
        items.push_back(json::array({item.code, item.rounds}));
        // Older PL1 readers consume just the first two fields.
        if (item.secs > 0) items.back().push_back(item.secs);
    }
    return "PL1." + encode64(json{{"n", playlist.name}, {"d", items}}.dump(-1, ' ', false));
}

std::optional<Playlist> decode_playlist_share_code(std::string_view code)
{
    while (!code.empty() && std::isspace(static_cast<unsigned char>(code.front()))) code.remove_prefix(1);
    while (!code.empty() && std::isspace(static_cast<unsigned char>(code.back()))) code.remove_suffix(1);
    if (code.starts_with("PL1.")) code.remove_prefix(4);
    const auto decoded = decode64(code);
    if (!decoded) return std::nullopt;
    try {
        const auto obj = json::parse(*decoded);
        if (!obj.is_object() || !obj.contains("d") || !obj["d"].is_array()) return std::nullopt;
        Playlist p;
        p.name = obj.value("n", std::string("Shared playlist"));
        if (p.name.empty()) p.name = "Shared playlist";
        std::size_t pos = 0;
        int chars = 0;
        while (pos < p.name.size() && chars < 40) {
            const auto c = static_cast<unsigned char>(p.name[pos]);
            pos += c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
            ++chars;
        }
        if (pos < p.name.size()) p.name.resize(pos);
        for (const auto& item : obj["d"]) {
            if (!item.is_array() || item.empty() || !item[0].is_string()) continue;
            auto drill = item[0].get<std::string>();
            if (!valid_code(drill)) continue;
            p.items.push_back({std::move(drill), item.size() > 1 ? read_rounds(item[1]) : 1,
                               item.size() > 2 ? read_seconds(item[2]) : 0});
        }
        return p;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

int playlist_minutes(const Playlist& playlist)
{
    double seconds = 0;
    for (const auto& item : playlist.items) seconds += item.rounds * (item.secs > 0 ? item.secs : 75.0);
    return std::max(1, static_cast<int>(std::round(seconds / 60.0)));
}

int playlist_minutes(const Playlist& playlist, const std::map<std::string, LobbyDrillEntry>& catalog,
                     const DrillTweaksMap& tweaks)
{
    // The lobby already knows each scene duration. Mirror the queue's missing
    // drill filter and the launch-time length selector without loading scenes.
    double seconds = 0;
    for (const auto& item : playlist.items) {
        const auto entry = catalog.find(item.code);
        if (entry == catalog.end()) continue;
        const auto pick = tweaks.find(item.code);
        const auto length = playlist_length(entry->second.duration,
            pick == tweaks.end() ? 0 : pick->second.seconds, item.secs);
        seconds += item.rounds * (length ? length->current : 75.0);
    }
    if (seconds == 0) return 0;
    return static_cast<int>(std::clamp(std::round(seconds / 60.0), 1.0,
        static_cast<double>(std::numeric_limits<int>::max())));
}

std::optional<double> PlaylistRunItem::best() const
{
    std::optional<double> result;
    for (const auto score : scores) {
        if (!score || !valid_score(*score, timed)) continue;
        if (!result || (timed ? *score < *result : *score > *result)) result = score;
    }
    return result;
}

std::optional<double> PlaylistRun::total() const
{
    // Seconds never contribute points. Distinguish a genuine zero from a run
    // containing only timed drills or unplayed rows.
    std::optional<double> points;
    for (const auto& item : items) {
        if (item.timed) continue;
        for (const auto score : item.scores) {
            if (score && valid_score(*score, false)) points = points.value_or(0) + *score;
        }
    }
    if (points && !valid_score(*points, false)) return std::nullopt;
    return points;
}

bool PlaylistRun::partial() const
{
    return std::ranges::any_of(items, [](const auto& item) {
        return item.skipped || item.scores.empty() || std::ssize(item.scores) < item.rounds;
    });
}

PlaylistHistory playlist_history(const json& runs)
{
    PlaylistHistory history;
    if (!runs.is_array()) return history;
    // Native and browser v1 files both store newest first. Preserve that order
    // even when two runs have the same timestamp or no timestamp at all.
    for (const auto& saved : runs) {
        const auto pid = history_text(saved, "pid");
        if (pid.empty() || !saved.contains("items") || !saved["items"].is_array()) continue;
        PlaylistRun run{history_text(saved, "name"), history_number(saved, "at"), history_number(saved, "secs"), {}};
        for (const auto& row : saved["items"]) {
            if (!row.contains("timed") || !row["timed"].is_boolean() ||
                !row.contains("scores") || !row["scores"].is_array()) continue;
            PlaylistRunItem item;
            item.code = history_text(row, "code");
            item.name = history_text(row, "name");
            item.timed = row["timed"].get<bool>();
            item.skipped = row.contains("skipped") && row["skipped"] == true;
            if (history_number(row, "rounds") > 0) item.rounds = read_rounds(row["rounds"]);
            for (const auto& score : row["scores"]) {
                std::optional<double> value;
                if (score.is_number() && valid_score(score.get<double>(), item.timed)) value = score.get<double>();
                item.scores.push_back(value);
            }
            run.items.push_back(std::move(item));
        }
        if (!run.items.empty()) history[pid].push_back(std::move(run));
    }
    return history;
}

json playlist_run_json(const std::string& pid, const PlaylistRun& run)
{
    auto items = json::array();
    for (const auto& item : run.items) {
        auto scores = json::array();
        for (const auto score : item.scores) {
            if (score && valid_score(*score, item.timed)) scores.push_back(*score);
            else scores.push_back(nullptr);
        }
        items.push_back({{"code", item.code}, {"name", item.name}, {"timed", item.timed},
                         {"rounds", item.rounds}, {"skipped", item.skipped}, {"scores", std::move(scores)}});
    }
    return {{"id", std::to_string(run.at)}, {"pid", pid}, {"name", run.name}, {"at", run.at},
            {"secs", run.secs}, {"total", run.total().value_or(0)}, {"items", std::move(items)}};
}

std::optional<double> playlist_best(const std::vector<DrillHistory::RunSummary>& runs,
                                    const std::vector<std::string>& codes, bool timed)
{
    std::optional<double> best;
    for (const auto& run : runs) {
        if (std::ranges::find(codes, run.drill) == codes.end()) continue;
        const auto value = run.value(timed);
        if (value && (!best || (timed ? *value < *best : *value > *best))) best = value;
    }
    return best;
}

std::optional<PlaylistScore> playlist_record_result(
    std::vector<DrillHistory::RunSummary>& runs, const std::vector<std::string>& codes,
    bool timed, const DrillHistory::RunSummary& saved)
{
    // all_runs() is ordered by SQLite id. Reject a stale results screen, even
    // when the next row happens to be another round of the same drill.
    if (codes.empty() || saved.drill != codes.front() || saved.id <= 0 ||
        (!runs.empty() && saved.id <= runs.back().id)) return std::nullopt;
    const PlaylistScore score{playlist_best(runs, codes, timed), saved.value(timed)};
    // The session already wrote this attempt to disk. A retry replaces its
    // playlist score, but it remains a real attempt for the next PB comparison.
    runs.push_back(saved);
    return score;
}

std::vector<PlaylistItem> playlist_queue(const Playlist& playlist, std::mt19937& random)
{
    auto queue = playlist.items;
    if (playlist.shuffle) std::shuffle(queue.begin(), queue.end(), random);
    return queue;
}

bool playlist_advance(const std::vector<PlaylistItem>& queue, std::size_t& index, int& round)
{
    if (index >= queue.size()) return false;
    if (++round >= queue[index].rounds) { round = 0; ++index; }
    return index < queue.size();
}

} // namespace av::sim
