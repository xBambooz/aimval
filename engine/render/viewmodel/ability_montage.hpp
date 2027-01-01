#pragma once

// Timeline of the first person ability montages (tools/skins/export-ability-1p.cjs writes the
// table). Pure functions of time: which clip frame plays, how much it covers the item pose and
// which notifies fired.

#include "ability_play.hpp"

#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace av::vm {

struct MontageSegment {
    std::string clip;
    float start{};  // Montage second the segment begins at.
    float from{};   // Clip second at `start`.
    float to{};     // Last clip second the segment reaches.
    float rate{1};  // Clip seconds per montage second.
};

struct MontageNotify {
    std::string name, asset, socket;
    AbilityNotifyKind kind{};
    float time{}, duration{};
};

struct Montage {
    float length{};  // Montage seconds, one pass.
    float rate{1};   // Montage seconds per real second.
    float blend_in{}, blend_out{};  // Real seconds.
    float loop_from{-1};            // Negative: plays once.
    float prop_rate{1}, prop_loop_from{-1};
    std::vector<MontageSegment> segments, prop;
    std::vector<MontageNotify> notifies;
};

using MontageTable = std::map<std::string, Montage, std::less<>>;

[[nodiscard]] MontageTable read_montages(const nlohmann::json& montages);

struct MontageFrame {
    const MontageSegment* segment{};
    float seconds{};  // Time inside segment->clip.
};

// `time` is montage time since the start and may exceed one pass. A looped timeline wraps,
// a single pass holds its last frame.
[[nodiscard]] std::optional<MontageFrame> montage_frame(const std::vector<MontageSegment>& segments,
                                                        float loop_from, float time);

[[nodiscard]] std::optional<MontageFrame> outgoing_montage_frame(
    const MontageTable& table, const AbilityPlay& play, float blend_weight);

[[nodiscard]] bool montage_finished(const Montage& montage, float seconds);

// Cover of the ability pose over the item pose, `seconds` real seconds after the start.
[[nodiscard]] float montage_weight(const Montage& montage, float seconds);

// Calls `fire(notify, late)` for notifies in (after, until], both in unwrapped montage seconds.
// `late` is in real seconds.
void montage_notifies(const Montage& montage, float after, float until,
                      const std::function<void(const MontageNotify&, float)>& fire);

}
