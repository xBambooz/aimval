#pragma once

#include "av/net/transport.hpp"
#include "av/sim/collision.hpp"

#include <array>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace av::net {

// Agents with a smoke the Duel editor can place. The index is the wire id (DuelSmokeState::agent).
// data/rulesets/smokes.json holds the timings and radius of each.
inline constexpr std::array<std::string_view, 4> smokeAgents{"omen", "clove", "brimstone", "jett"};
inline constexpr std::size_t maxSceneSmokes = 6;
inline constexpr double maxSmokeDelay = 120;

[[nodiscard]] std::optional<std::uint8_t> smoke_agent_index(std::string_view agent);

// Seconds and meters, from game data (see the note in data/rulesets/smokes.json).
struct SmokeKind {
    double radius = 0, expand = 0, duration = 0, contract = 0, telegraph = 0;
};

struct SmokeTable {
    std::array<SmokeKind, smokeAgents.size()> kinds{};
    std::array<bool, smokeAgents.size()> known{};
    [[nodiscard]] static SmokeTable load(const std::filesystem::path& file);
    [[nodiscard]] const SmokeKind* find(std::uint8_t agent) const
    {
        return agent < kinds.size() && known[agent] ? &kinds[agent] : nullptr;
    }
};

// A smoke as the server and clients agree on it: absolute tick the smoke finishes forming
// (a smoke placed with delay 0 is already formed at round start, so form = round start - expand).
struct SmokeInstance {
    std::uint8_t agent = 0;
    sim::Vec3 position{};
    Tick form = 0;
};

enum class SmokePhase { pending, forming, holding, dispersing, gone };

struct SmokeSphere {
    sim::Vec3 center{};
    double radius = 0;
};

[[nodiscard]] Tick smoke_ticks(double seconds);
// form is the tick the expand starts. forming covers the expand, holding blocks sight until
// duration after the form, dispersing is the outro.
[[nodiscard]] SmokePhase smoke_phase(const SmokeKind& kind, Tick form, Tick now);
[[nodiscard]] bool smoke_blocks_sight(const SmokeKind& kind, Tick form, Tick now);
[[nodiscard]] std::vector<SmokeSphere> active_smokes(std::span<const SmokeInstance> smokes,
                                                     const SmokeTable& table, Tick now);
// True when the segment a to b passes through any sphere (an eye inside a smoke sees nothing).
[[nodiscard]] bool smoke_occludes(std::span<const SmokeSphere> smokes, sim::Vec3 a, sim::Vec3 b);

} // namespace av::net
