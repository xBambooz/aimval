#pragma once

#include "av/sim/drill_round.hpp"

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <nlohmann/json.hpp>
#include <vector>

namespace av::client {

#define AV_RECORD_FIELDS(X) \
    X(meleeSwingCount) X(movement.forward) X(movement.strafe) X(movement.view.yaw) X(movement.view.pitch) \
    X(movement.jump) X(movement.crouch) X(movement.walk) X(movement.use) \
    X(fire) X(reload) X(alternate) X(inspect) X(inspectHeld) X(naruKami) X(kuronamiMelee) \
    X(ability1) X(ability1Held) X(ability2) X(ability3) X(ultimate) X(glide) X(weaponSelect)

class DrillRecording {
public:
    explicit DrillRecording(std::uint32_t seed) : seed_(seed) {}
    DrillRecording(std::uint32_t seed, std::string agent, std::string movement_ruleset)
        : seed_(seed), agent_(std::move(agent)), movement_ruleset_(std::move(movement_ruleset)) {}

    [[nodiscard]] std::uint32_t seed() const { return seed_; }
    [[nodiscard]] const std::optional<std::string>& agent() const { return agent_; }
    [[nodiscard]] const std::optional<std::string>& movement_ruleset() const { return movement_ruleset_; }
    [[nodiscard]] const std::vector<sim::DrillInput>& inputs() const { return inputs_; }

    static constexpr std::size_t maxInputs = 128 * 60 * 60;

    [[nodiscard]] std::optional<nlohmann::json> to_json() const
    {
        nlohmann::json result = {{"version", 1}, {"seed", seed_}, {"inputs", nlohmann::json::array()}};
        if (agent_) {
            if (!valid_metadata(*agent_, *movement_ruleset_)) return std::nullopt;
            result["version"] = 2;
            result["agent"] = *agent_;
            result["movementRuleset"] = *movement_ruleset_;
        }
        for (const auto& input : inputs_) {
            if (!std::isfinite(input.movement.forward) || !std::isfinite(input.movement.strafe) ||
                !std::isfinite(input.movement.view.yaw) || !std::isfinite(input.movement.view.pitch) ||
                (input.shotView && (!std::isfinite(input.shotView->yaw) || !std::isfinite(input.shotView->pitch)))) return std::nullopt;
            nlohmann::json row;
#define AV_RECORD_FIELD(field) row[#field] = input.field;
            AV_RECORD_FIELDS(AV_RECORD_FIELD)
#undef AV_RECORD_FIELD
            row["shotView"] = input.shotView ? nlohmann::json::array({input.shotView->yaw, input.shotView->pitch}) : nlohmann::json(nullptr);
            row["zoom"] = input.zoom ? nlohmann::json(*input.zoom) : nlohmann::json(nullptr);
            result["inputs"].push_back(std::move(row));
        }
        return result;
    }

    [[nodiscard]] static std::optional<DrillRecording> from_json(const nlohmann::json& data)
    {
        try {
            if (!data.is_object() || !data.at("version").is_number_integer() ||
                (data.at("version") != 1 && data.at("version") != 2) ||
                !data.at("seed").is_number_integer() ||
                !data.at("inputs").is_array() || data.at("inputs").size() > maxInputs) return std::nullopt;
            std::uint32_t seed;
            if (!read_field(data.at("seed"), seed)) return std::nullopt;
            DrillRecording result(seed);
            if (data.at("version") == 2) {
                if (data.size() != 5 || !data.at("agent").is_string() || !data.at("movementRuleset").is_string()) return std::nullopt;
                auto agent = data.at("agent").get<std::string>();
                auto ruleset = data.at("movementRuleset").get<std::string>();
                if (!valid_metadata(agent, ruleset)) return std::nullopt;
                result.agent_ = std::move(agent);
                result.movement_ruleset_ = std::move(ruleset);
            }
            for (const auto& row : data.at("inputs")) {
                if (!row.is_object()) return std::nullopt;
                sim::DrillInput input;
#define AV_READ_FIELD(field) if (!read_field(row.at(#field), input.field)) return std::nullopt;
                AV_RECORD_FIELDS(AV_READ_FIELD)
#undef AV_READ_FIELD
                const auto& view = row.at("shotView");
                if (!view.is_null()) {
                    if (!view.is_array() || view.size() != 2) return std::nullopt;
                    sim::ViewAngles angles;
                    if (!read_field(view[0], angles.yaw) || !read_field(view[1], angles.pitch)) return std::nullopt;
                    input.shotView = angles;
                }
                const auto& zoom = row.at("zoom");
                if (!zoom.is_null()) {
                    int value;
                    if (!read_field(zoom, value)) return std::nullopt;
                    input.zoom = value;
                }
                result.inputs_.push_back(input);
            }
            return result;
        } catch (const nlohmann::json::exception&) { return std::nullopt; }
    }

    bool append(std::uint64_t tick, const sim::DrillInput& input)
    {
        if (tick != inputs_.size() || inputs_.size() >= maxInputs) return false;
        inputs_.push_back(input);
        return true;
    }

private:
    static bool valid_metadata(const std::string& agent, const std::string& ruleset)
    {
        return (agent == "none" || agent == "jett" || agent == "neon" || agent == "chamber" ||
                agent == "reyna" || agent == "iso" || agent == "raze") &&
               (ruleset == "valorant" || ruleset == "upstream");
    }
    static bool read_field(const nlohmann::json& j, bool& value)
    {
        if (!j.is_boolean()) return false;
        value = j.get<bool>();
        return true;
    }
    static bool read_field(const nlohmann::json& j, double& value)
    {
        if (!j.is_number()) return false;
        value = j.get<double>();
        return std::isfinite(value);
    }
    template<typename T> static bool read_field(const nlohmann::json& j, T& value)
    {
        if (!j.is_number_integer()) return false;
        if (j.is_number_unsigned()) {
            if (j.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<T>::max())) return false;
        } else {
            const auto n = j.get<std::int64_t>();
            if constexpr (std::numeric_limits<T>::is_signed) {
                if (n < std::numeric_limits<T>::min() || n > std::numeric_limits<T>::max()) return false;
            } else if (n < 0 || static_cast<std::uint64_t>(n) > std::numeric_limits<T>::max()) return false;
        }
        value = j.get<T>();
        return true;
    }
    std::uint32_t seed_;
    std::optional<std::string> agent_;
    std::optional<std::string> movement_ruleset_;
    std::vector<sim::DrillInput> inputs_;
};

#undef AV_RECORD_FIELDS

}
