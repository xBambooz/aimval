#pragma once

#include "av/sim/drill_round.hpp"

#include <cmath>
#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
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

    [[nodiscard]] std::uint32_t seed() const { return seed_; }
    [[nodiscard]] const std::vector<sim::DrillInput>& inputs() const { return inputs_; }

    static constexpr std::size_t maxInputs = 128 * 60 * 60;

    [[nodiscard]] std::optional<nlohmann::json> to_json() const
    {
        nlohmann::json result = {{"version", 1}, {"seed", seed_}, {"inputs", nlohmann::json::array()}};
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
            if (!data.is_object() || !data.at("version").is_number_integer() || data.at("version") != 1 ||
                !data.at("seed").is_number_integer() || data.at("seed") < 0 ||
                data.at("seed") > std::numeric_limits<std::uint32_t>::max() ||
                !data.at("inputs").is_array() || data.at("inputs").size() > maxInputs) return std::nullopt;
            DrillRecording result(data.at("seed").get<std::uint32_t>());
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

    [[nodiscard]] nlohmann::json to_json() const
    {
        if (inputs_.size() > 100000) throw std::invalid_argument("too many ticks");
        nlohmann::json rows = nlohmann::json::array();
        for (const auto& i : inputs_) {
            const auto& m = i.movement;
            if (!std::isfinite(m.forward) || !std::isfinite(m.strafe) ||
                !std::isfinite(m.view.yaw) || !std::isfinite(m.view.pitch) ||
                (i.shotView && (!std::isfinite(i.shotView->yaw) || !std::isfinite(i.shotView->pitch))))
                throw std::invalid_argument("non-finite input");
            rows.push_back(nlohmann::json::array({i.meleeSwingCount, m.forward, m.strafe,
                m.view.yaw, m.view.pitch, m.jump, m.crouch, m.walk, m.use,
                i.shotView ? nlohmann::json::array({i.shotView->yaw, i.shotView->pitch}) : nlohmann::json(nullptr),
                i.fire, i.reload, i.alternate, i.inspect, i.inspectHeld, i.naruKami,
                i.kuronamiMelee, i.zoom ? nlohmann::json(*i.zoom) : nlohmann::json(nullptr),
                i.ability1, i.ability1Held, i.ability2, i.ability3, i.ultimate, i.glide, i.weaponSelect}));
        }
        return {{"version", 1}, {"seed", seed_}, {"inputs", std::move(rows)}};
    }

    static DrillRecording from_json(const nlohmann::json& value)
    {
        using json = nlohmann::json;
        const auto invalid = [] { throw std::invalid_argument("invalid drill recording"); };
        const auto unsigned_value = [&](const json& v, std::uint64_t max) -> std::uint64_t {
            if (!v.is_number_integer()) invalid();
            if (!v.is_number_unsigned() && v.get<std::int64_t>() < 0) invalid();
            const auto n = v.get<std::uint64_t>();
            if (n > max) invalid();
            return n;
        };
        const auto number = [&](const json& v) {
            if (!v.is_number()) invalid();
            const auto n = v.get<double>();
            if (!std::isfinite(n)) invalid();
            return n;
        };
        const auto boolean = [&](const json& v) {
            if (!v.is_boolean()) invalid();
            return v.get<bool>();
        };
        if (!value.is_object() || !value.contains("version") || !value.contains("seed") ||
            !value.contains("inputs") || unsigned_value(value.at("version"), 1) != 1 ||
            !value.at("inputs").is_array() || value.at("inputs").size() > 100000) invalid();
        DrillRecording result(static_cast<std::uint32_t>(unsigned_value(value.at("seed"), UINT32_MAX)));
        for (const auto& row : value.at("inputs")) {
            if (!row.is_array() || row.size() != 25) invalid();
            sim::DrillInput i;
            i.meleeSwingCount = static_cast<unsigned>(unsigned_value(row[0], std::numeric_limits<unsigned>::max()));
            auto& m = i.movement;
            m.forward = number(row[1]); m.strafe = number(row[2]);
            m.view.yaw = number(row[3]); m.view.pitch = number(row[4]);
            m.jump = boolean(row[5]); m.crouch = boolean(row[6]); m.walk = boolean(row[7]); m.use = boolean(row[8]);
            if (!row[9].is_null()) {
                if (!row[9].is_array() || row[9].size() != 2) invalid();
                i.shotView = sim::ViewAngles{number(row[9][0]), number(row[9][1])};
            }
            i.fire = boolean(row[10]); i.reload = boolean(row[11]); i.alternate = boolean(row[12]);
            i.inspect = boolean(row[13]); i.inspectHeld = boolean(row[14]); i.naruKami = boolean(row[15]);
            i.kuronamiMelee = boolean(row[16]);
            if (!row[17].is_null()) {
                if (!row[17].is_number_integer()) invalid();
                if (row[17].is_number_unsigned()) {
                    const auto n = row[17].get<std::uint64_t>();
                    if (n > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) invalid();
                    i.zoom = static_cast<int>(n);
                } else {
                    const auto n = row[17].get<std::int64_t>();
                    if (n < std::numeric_limits<int>::min() || n > std::numeric_limits<int>::max()) invalid();
                    i.zoom = static_cast<int>(n);
                }
            }
            i.ability1 = boolean(row[18]); i.ability1Held = boolean(row[19]); i.ability2 = boolean(row[20]);
            i.ability3 = boolean(row[21]); i.ultimate = boolean(row[22]); i.glide = boolean(row[23]);
            i.weaponSelect = boolean(row[24]);
            result.inputs_.push_back(i);
        }
        return result;
    }

private:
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
        if (!j.is_number_integer() || j < std::numeric_limits<T>::min() || j > std::numeric_limits<T>::max()) return false;
        value = j.get<T>();
        return true;
    }
    std::uint32_t seed_;
    std::vector<sim::DrillInput> inputs_;
};

#undef AV_RECORD_FIELDS

}
