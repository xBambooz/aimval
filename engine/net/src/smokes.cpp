#include "av/net/smokes.hpp"

#include "av/core/json.hpp"

#include <glm/geometric.hpp>
#include <algorithm>
#include <cmath>

namespace av::net {

std::optional<std::uint8_t> smoke_agent_index(std::string_view agent)
{
    const auto found = std::ranges::find(smokeAgents, agent);
    if (found == smokeAgents.end()) return std::nullopt;
    return static_cast<std::uint8_t>(found - smokeAgents.begin());
}

SmokeTable SmokeTable::load(const std::filesystem::path& file)
{
    SmokeTable table;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) return table;
    const auto doc = read_json(file);
    const auto& agents = doc.at("agents");
    for (std::size_t i = 0; i < smokeAgents.size(); ++i) {
        const auto found = agents.find(std::string(smokeAgents[i]));
        if (found == agents.end()) continue;
        SmokeKind kind{found->at("radius").get<double>(), found->at("expand").get<double>(),
                       found->at("duration").get<double>(), found->at("contract").get<double>(),
                       found->at("telegraph").get<double>()};
        if (!(kind.radius > 0 && kind.radius < 50 && kind.duration > 0 && kind.duration < 600
              && kind.expand >= 0 && kind.contract >= 0 && kind.telegraph >= 0)) {
            continue;
        }
        table.kinds[i] = kind;
        table.known[i] = true;
    }
    return table;
}

Tick smoke_ticks(double seconds)
{
    return static_cast<Tick>(std::llround(std::max(0.0, seconds) * tickRate));
}

SmokePhase smoke_phase(const SmokeKind& kind, Tick form, Tick now)
{
    if (now < form) return SmokePhase::pending;
    const Tick expand = smoke_ticks(kind.expand);
    const Tick end = form + smoke_ticks(kind.duration);
    if (now < form + expand) return SmokePhase::forming;
    if (now < end) return SmokePhase::holding;
    if (now < end + smoke_ticks(kind.contract)) return SmokePhase::dispersing;
    return SmokePhase::gone;
}

bool smoke_blocks_sight(const SmokeKind& kind, Tick form, Tick now)
{
    return smoke_phase(kind, form, now) == SmokePhase::holding;
}

std::vector<SmokeSphere> active_smokes(std::span<const SmokeInstance> smokes,
                                       const SmokeTable& table, Tick now)
{
    std::vector<SmokeSphere> result;
    for (const auto& smoke : smokes) {
        const auto* kind = table.find(smoke.agent);
        if (kind && smoke_blocks_sight(*kind, smoke.form, now)) {
            result.push_back({smoke.position, kind->radius});
        }
    }
    return result;
}

bool smoke_occludes(std::span<const SmokeSphere> smokes, sim::Vec3 a, sim::Vec3 b)
{
    const auto delta = b - a;
    const double lengthSquared = glm::dot(delta, delta);
    for (const auto& smoke : smokes) {
        // Closest point of the segment to the centre.
        double t = lengthSquared > 0 ? glm::dot(smoke.center - a, delta) / lengthSquared : 0;
        t = std::clamp(t, 0.0, 1.0);
        const auto closest = a + delta * t;
        const auto offset = closest - smoke.center;
        if (glm::dot(offset, offset) <= smoke.radius * smoke.radius) return true;
    }
    return false;
}

} // namespace av::net
