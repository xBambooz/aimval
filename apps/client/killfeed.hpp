#pragma once

#include "name_gradient.hpp"

// Duel killfeed model: rows, palette, timing and wallbang detection. Layout facts come from the
// VALORANT UMG exports under UI/InGame/HUD/KillCallout/KillFeed_Assists (KillFeedRow,
// KillFeed_Participant, WBP_KillFeedRow_Base defaults).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aimval {

enum class KillFeedSide : std::uint8_t { self, ally, enemy };

struct KillFeedColors {
    std::array<float, 3> primary{}, secondary{}, tertiary{};
};

// WBP_KillFeedRow_Base defaults: SelfDefaultColorPalette, AllyDefaultColorPalette,
// EnemyDefaultColorPalette (linear colors from the export, shown as sRGB bytes).
// Get Participant Colors selects ally or enemy for all participants, including self.
// SetParticipantColor applies palette primary to BGGradient; SetArrowColor applies
// each participant's primary to its arrow and the left primary to AnimateIn's brush.
// MeBorder has fixed widget tint E7EC77.
[[nodiscard]] inline KillFeedColors killfeed_colors(KillFeedSide side)
{
    const auto rgb = [](int r, int g, int b) {
        return std::array<float, 3>{r / 255.f, g / 255.f, b / 255.f};
    };
    switch (side) {
    case KillFeedSide::self:
        return {rgb(0xEE, 0xED, 0x89), rgb(0xCA, 0xCD, 0x99), rgb(0xF9, 0xFF, 0x61)};
    case KillFeedSide::ally:
        return {rgb(0x66, 0xC3, 0xA9), rgb(0xA3, 0xE3, 0xCF), rgb(0xD1, 0xFF, 0xF0)};
    case KillFeedSide::enemy:
        break;
    }
    return {rgb(0xF1, 0x5B, 0x56), rgb(0xE2, 0x97, 0x96), rgb(0xFF, 0xCF, 0xCE)};
}

[[nodiscard]] inline KillFeedColors killfeed_participant_colors(KillFeedSide side, bool same_team = false,
                                                                bool right = false)
{
    auto colors = killfeed_colors(side == KillFeedSide::self ? KillFeedSide::ally : side);
    if (same_team && right) std::swap(colors.primary, colors.secondary);
    return colors;
}

[[nodiscard]] inline bool killfeed_me_border(KillFeedSide side) { return side == KillFeedSide::self; }

struct KillFeedAssister {
    std::string agent;
    int color{-1};
    KillFeedSide side{KillFeedSide::enemy};
};

struct KillFeedEntry {
    std::string killer_name, victim_name;
    std::string killer_agent, victim_agent; // portrait ids under ui/hud/killfeed/portraits
    int killer_color{-1}; // 0..7 Vulcan KAY/O portrait, -1 for the stock portrait
    int victim_color{-1};
    std::string weapon;                     // weapon id, icon under ui/hud/weapons
    KillFeedSide killer_side{KillFeedSide::self};
    KillFeedSide victim_side{KillFeedSide::enemy};
    bool headshot{};
    bool wallbang{};
    double start{}; // session seconds when the row appeared
    unsigned round_kill_number{};
    std::vector<KillFeedAssister> assisters;
    std::uint64_t killer_session{}, victim_session{};
};

struct KillFeedRow : KillFeedEntry {
    float alpha{1.f};  // RenderOpacity of the whole row
    float flash{};     // AnimateIn overlay opacity
    float rise{};      // OutAnim RenderTransform translation, in 1080p pixels (negative is up)
    NameGradient killer_gradient{}, victim_gradient{};
};

namespace killfeed {

// WBP_KillFeedAssister's AssistPortrait size.
inline constexpr float assist_width = 36.f, assist_height = 18.f;

// WBP_KillFeedRow_Base::SetTextForKillNumber hides 0 to 2 and defaults to X.
[[nodiscard]] inline const char* round_kill_numeral(unsigned number)
{
    constexpr std::array numerals{"", "", "", "III", "IV", "V", "VI", "VII", "VIII", "IX", "X"};
    return numerals[std::min(number, 10u)];
}

// Only recognized bot ranks are displayed; preserve human names verbatim.
[[nodiscard]] inline std::string duel_bot_name(std::string_view rank)
{
    constexpr std::array<std::string_view, 9> ids{"iron", "bronze", "silver", "gold",
        "platinum", "diamond", "ascendant", "immortal", "radiant"};
    constexpr std::array<std::string_view, 9> names{"Iron Bot", "Bronze Bot", "Silver Bot",
        "Gold Bot", "Platinum Bot", "Diamond Bot", "Ascendant Bot", "Immortal Bot", "Radiant Bot"};
    for (std::size_t i = 0; i < ids.size(); ++i)
        if (rank == ids[i]) return std::string(names[i]);
    constexpr std::array<std::string_view, 5> pro_ids{
        "nrg-ethan", "nrg-mada", "nrg-skuba", "nrg-eeiu", "nrg-zekken"};
    constexpr std::array<std::string_view, 5> pro_names{
        "NRG Ethan Bot", "NRG mada Bot", "NRG skuba Bot", "NRG eeiu Bot", "NRG zekken Bot"};
    for (std::size_t i = 0; i < pro_ids.size(); ++i)
        if (rank == pro_ids[i]) return std::string(pro_names[i]);
    return "Bot";
}

// KillFeedRow InAnim: the AnimateIn overlay holds at 1 until tick 3028 and reaches 0 at 4591
// (60000 ticks per second). OutAnim: opacity 1 to 0 and a 10 px rise over 5874 ticks, then the
// animation ends at tick 29703 and the row is removed.
inline constexpr double tick_seconds = 1.0 / 60000.0;
inline constexpr double flash_hold = 3028 * tick_seconds;
inline constexpr double flash_end = 4591 * tick_seconds;
inline constexpr double fade_seconds = 5874 * tick_seconds;
inline constexpr double out_seconds = 29703 * tick_seconds;
inline constexpr float rise_pixels = -10.f;
// WBP_KillFeedRow_Base PopulateKillFeedRow: K2_SetTimerDelegate(EndKillFeedEntry, 5.0, false)
// starts OutAnim 5 seconds after the row appears. The row cap is not in the exports.
inline constexpr double hold_seconds = 5.0;
inline constexpr std::size_t max_rows = 5;

// Curves in the export use cubic interpolation with zero tangents.
[[nodiscard]] inline double smooth(double t)
{
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

[[nodiscard]] inline double lifetime() { return hold_seconds + out_seconds; }

[[nodiscard]] inline bool shown(const KillFeedEntry& entry, double now)
{
    return now >= entry.start && now < entry.start + lifetime();
}

[[nodiscard]] inline KillFeedRow row_at(const KillFeedEntry& entry, double now)
{
    KillFeedRow row{entry};
    const double age = now - entry.start;
    if (age < flash_hold) {
        row.flash = 1.f;
    } else if (age < flash_end) {
        row.flash = static_cast<float>(1.0 - smooth((age - flash_hold) / (flash_end - flash_hold)));
    } else {
        row.flash = 0.f;
    }
    const double out = age - hold_seconds;
    if (out > 0) {
        const double t = smooth(out / fade_seconds);
        row.alpha = static_cast<float>(1.0 - t);
        row.rise = static_cast<float>(rise_pixels * t);
    }
    return row;
}

// Rows still on screen, oldest first, at most max_rows (the newest ones).
[[nodiscard]] inline std::vector<KillFeedRow> rows(std::span<const KillFeedEntry> entries, double now)
{
    std::vector<KillFeedRow> out;
    for (const auto& entry : entries) {
        if (shown(entry, now)) out.push_back(row_at(entry, now));
    }
    if (out.size() > max_rows) out.erase(out.begin(), out.end() - static_cast<std::ptrdiff_t>(max_rows));
    return out;
}

// KillFeedGradient's compiled pixel shader: plate opacity across a participant, 0 at the outer edge.
[[nodiscard]] inline float plate_alpha(float u)
{
    return std::clamp((u * u * u + u) * 1.5f - u * u * 1.5f, 0.f, 1.f);
}

using Point = std::array<float, 3>;

// A kill counts as a wallbang when a wall hole lies on the shot line before the victim. Holes
// behind the victim and holes from other pellets off the line do not count.
[[nodiscard]] inline bool through_wall(const Point& origin, const Point& target,
                                       std::span<const Point> holes)
{
    const std::array<double, 3> line{target[0] - double(origin[0]), target[1] - double(origin[1]),
                                     target[2] - double(origin[2])};
    const double length_sq = line[0] * line[0] + line[1] * line[1] + line[2] * line[2];
    if (length_sq < 1e-9) return false;
    const double length = std::sqrt(length_sq);
    constexpr double line_tolerance = 0.25;
    constexpr double target_margin = 0.05;
    for (const auto& hole : holes) {
        const std::array<double, 3> to{hole[0] - double(origin[0]), hole[1] - double(origin[1]),
                                       hole[2] - double(origin[2])};
        const double along = (to[0] * line[0] + to[1] * line[1] + to[2] * line[2]) / length_sq;
        if (along <= 0.0 || along * length >= length - target_margin) continue;
        const std::array<double, 3> off{to[0] - line[0] * along, to[1] - line[1] * along,
                                        to[2] - line[2] * along};
        if (off[0] * off[0] + off[1] * off[1] + off[2] * off[2] <= line_tolerance * line_tolerance) {
            return true;
        }
    }
    return false;
}

} // namespace killfeed
} // namespace aimval
