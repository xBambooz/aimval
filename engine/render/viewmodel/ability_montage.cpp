#include "ability_montage.hpp"

#include <algorithm>
#include <cmath>

namespace av::vm {
namespace {

std::vector<MontageSegment> read_segments(const nlohmann::json& list)
{
    std::vector<MontageSegment> out;
    for (const auto& s : list) {
        out.push_back({s.at("clip").get<std::string>(), s.value("start", 0.f),
                       s.value("from", 0.f), s.value("to", 0.f), s.value("rate", 1.f)});
    }
    return out;
}

AbilityNotifyKind notify_kind(const std::string& kind)
{
    if (kind == "particle") return AbilityNotifyKind::particle;
    if (kind == "audio") return AbilityNotifyKind::audio;
    if (kind == "bone_hide") return AbilityNotifyKind::bone_hide;
    if (kind == "item_hide") return AbilityNotifyKind::item_hide;
    return AbilityNotifyKind::other;
}

}

MontageTable read_montages(const nlohmann::json& montages)
{
    MontageTable table;
    for (const auto& [key, m] : montages.items()) {
        Montage out;
        out.length = m.at("length").get<float>();
        out.rate = m.value("rate", 1.f);
        out.blend_in = m.value("blendIn", 0.f);
        out.blend_out = m.value("blendOut", 0.f);
        const auto loop = [&m](const char* name) {
            return m.contains(name) && m.at(name).is_number() ? m.at(name).get<float>() : -1.f;
        };
        out.loop_from = loop("loopFrom");
        out.prop_loop_from = loop("propLoopFrom");
        out.prop_rate = m.value("propRate", 1.f);
        out.segments = read_segments(m.at("segments"));
        if (m.contains("prop")) out.prop = read_segments(m.at("prop"));
        for (const auto& n : m.value("notifies", nlohmann::json::array())) {
            out.notifies.push_back({n.value("name", ""), n.value("asset", ""),
                                    n.value("socket", ""), notify_kind(n.value("kind", "")),
                                    n.value("time", 0.f), n.value("duration", 0.f)});
        }
        table.emplace(key, std::move(out));
    }
    return table;
}

std::optional<MontageFrame> montage_frame(const std::vector<MontageSegment>& segments,
                                          float loop_from, float time)
{
    if (segments.empty()) return std::nullopt;
    float end = 0;
    for (const auto& s : segments) {
        end = std::max(end, s.start + (s.to - s.from) / std::max(s.rate, 1e-4f));
    }
    if (loop_from >= 0 && end > loop_from && time >= end) {
        time = loop_from + std::fmod(time - loop_from, end - loop_from);
    }
    const MontageSegment* current = &segments.front();
    for (const auto& s : segments) {
        if (s.start <= time + 1e-5f && s.start >= current->start) current = &s;
    }
    const float local = current->from + std::max(0.f, time - current->start) * current->rate;
    return MontageFrame{current, std::min(local, current->to)};
}

std::optional<MontageFrame> outgoing_montage_frame(const MontageTable& table,
                                                    const AbilityPlay& play, float blend_weight)
{
    if (blend_weight >= 1.f || play.outgoing_seconds < 0 || play.outgoing_montage.empty())
        return std::nullopt;
    const auto prior = table.find(play.outgoing_montage);
    if (prior == table.end() || montage_finished(prior->second, play.outgoing_seconds))
        return std::nullopt;
    const auto& montage = prior->second;
    return montage_frame(montage.segments, montage.loop_from, play.outgoing_seconds * montage.rate);
}

bool montage_finished(const Montage& montage, float seconds)
{
    return montage.loop_from < 0 && seconds * montage.rate >= montage.length;
}

float montage_weight(const Montage& montage, float seconds)
{
    float weight = 1;
    if (montage.blend_in > 0) weight = std::clamp(seconds / montage.blend_in, 0.f, 1.f);
    if (montage.loop_from < 0 && montage.blend_out > 0) {
        const float left = montage.length / std::max(montage.rate, 1e-4f) - seconds;
        weight = std::min(weight, std::clamp(left / montage.blend_out, 0.f, 1.f));
    }
    return weight;
}

void montage_notifies(const Montage& montage, float after, float until,
                      const std::function<void(const MontageNotify&, float)>& fire)
{
    const float period = montage.loop_from >= 0 ? montage.length - montage.loop_from : 0;
    for (const auto& notify : montage.notifies) {
        float at = notify.time;
        const bool repeats = period > 0 && notify.time >= montage.loop_from;
        // Only the last pass matters after a long gap.
        if (repeats && at <= after) at += (std::floor((after - at) / period) + 1) * period;
        if (at > after && at <= until) fire(notify, (until - at) / std::max(montage.rate, 1e-4f));
    }
}

}
