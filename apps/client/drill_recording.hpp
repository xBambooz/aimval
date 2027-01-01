#pragma once

#include "av/sim/drill_round.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace av::client {

// Keep the wire order of nlohmann's sorted object keys.
#define AV_RECORD_FIELDS(FLAG, NUMBER, SPECIAL) \
    FLAG(ability1) FLAG(ability1Held) FLAG(ability2) FLAG(ability3) FLAG(alternate) FLAG(fire) \
    FLAG(glide) FLAG(inspect) FLAG(inspectHeld) FLAG(kuronamiMelee) NUMBER(meleeSwingCount) \
    FLAG(movement.crouch) NUMBER(movement.forward) FLAG(movement.jump) NUMBER(movement.strafe) \
    FLAG(movement.use) NUMBER(movement.view.pitch) NUMBER(movement.view.yaw) FLAG(movement.walk) \
    FLAG(naruKami) FLAG(reload) SPECIAL(shotView) FLAG(ultimate) FLAG(weaponSelect) SPECIAL(zoom)
#define AV_SKIP_SPECIAL(field)

class DrillRecording {
public:
    explicit DrillRecording(std::uint32_t seed) : seed_(seed) {}
    DrillRecording(std::uint32_t seed, std::string agent, std::string movement_ruleset)
        : version_(3), seed_(seed), agent_(std::move(agent)),
          movement_ruleset_(std::move(movement_ruleset)) {}

    [[nodiscard]] std::uint32_t seed() const { return seed_; }
    [[nodiscard]] const std::optional<std::string>& agent() const { return agent_; }
    [[nodiscard]] const std::optional<std::string>& movement_ruleset() const { return movement_ruleset_; }
    [[nodiscard]] const std::vector<sim::DrillInput>& inputs() const { return inputs_; }

    [[nodiscard]] const nlohmann::json& events() const { return events_; }
    [[nodiscard]] const nlohmann::json& launch() const { return launch_; }
    [[nodiscard]] const nlohmann::json& recorded_result() const { return result_; }
    [[nodiscard]] const std::optional<std::string>& rank() const { return rank_; }
    [[nodiscard]] int rules() const { return rules_; }
    [[nodiscard]] bool legacy_ads_movement() const { return version_ < 3; }
    [[nodiscard]] bool nominal_cadence() const { return version_ >= 4 && !rules_; }
    [[nodiscard]] bool dash_dodge() const { return rules_ ? rules_ >= 3 : version_ >= 5; }
    [[nodiscard]] bool neon_slide_accuracy() const { return !rules_ && version_ >= 6; }
    void enable_live_clicks() { if (inputs_.empty() && !rules_ && !agent_ && version_ == 6) version_ = 8; }
    bool enable_neon_slide_accuracy() { if (!inputs_.empty() || rules_ || agent_ || version_ < 5) return false; version_ = 6; return true; }
    // Version 5 records the trainer-only Dash protection; versions 1 to 4 keep old round behavior.
    bool enable_dash_dodge() { if (!inputs_.empty() || rules_ || version_ < 4) return false; version_ = std::max(version_, 5); return true; }
    // Version 4 explicitly identifies nominal cadence so old recordings replay unchanged.
    bool enable_nominal_cadence() { if (!inputs_.empty() || rules_) return false; version_ = std::max(version_, 4); return true; }

    static constexpr std::size_t maxInputs = 128 * 60 * 60;

    [[nodiscard]] std::optional<std::string> dump(std::size_t limit) const
    {
        const auto header = metadata();
        if (!header) return std::nullopt;
        const auto empty = header->dump();
        // Only inputs is an array. Stream its rows between the brackets.
        const auto split = empty.find("[]") + 1;
        std::string out;
        constexpr std::size_t estimatedRowBytes = 520;
        out.reserve(std::min(limit, empty.size() + inputs_.size() * estimatedRowBytes));
        out.append(empty, 0, split);
        for (const auto& input : inputs_) {
            if (!valid_input(input)) return std::nullopt;
            if (out.back() != '[') out += ',';
            out += '{';
#define AV_APPEND_FLAG(field) out += input.field ? "\"" #field "\":true," : "\"" #field "\":false,";
#define AV_APPEND_FIELD(field) out += "\"" #field "\":"; append_value(out, input.field); out += ',';
            AV_RECORD_FIELDS(AV_APPEND_FLAG, AV_APPEND_FIELD, AV_APPEND_FIELD)
#undef AV_APPEND_FIELD
#undef AV_APPEND_FLAG
            out.back() = '}';
            if (out.size() > limit) return std::nullopt;
        }
        out.append(empty, split);
        if (out.size() > limit) return std::nullopt;
        return out;
    }

    [[nodiscard]] std::optional<nlohmann::json> to_json() const
    {
        auto result = metadata();
        if (!result) return std::nullopt;
        for (const auto& input : inputs_) {
            if (!valid_input(input)) return std::nullopt;
            nlohmann::json row;
#define AV_RECORD_FIELD(field) row[#field] = input.field;
            AV_RECORD_FIELDS(AV_RECORD_FIELD, AV_RECORD_FIELD, AV_SKIP_SPECIAL)
#undef AV_RECORD_FIELD
            row["shotView"] = input.shotView ? nlohmann::json::array({input.shotView->yaw, input.shotView->pitch}) : nlohmann::json(nullptr);
            row["zoom"] = input.zoom ? nlohmann::json(*input.zoom) : nlohmann::json(nullptr);
            (*result)["inputs"].push_back(std::move(row));
        }
        return result;
    }

    [[nodiscard]] static std::optional<DrillRecording> from_json(const nlohmann::json& data, std::string* error = nullptr)
    {
        try {
            if (data.contains("rules") || data.contains("doc")) return from_openvaim(data, error);
            if (!data.is_object() || !data.at("version").is_number_integer() ||
                data.at("version") < 1 || data.at("version") > 8 ||
                !data.at("seed").is_number_integer() ||
                !data.at("inputs").is_array() || data.at("inputs").size() > maxInputs) return std::nullopt;
            std::uint32_t seed;
            if (!read_field(data.at("seed"), seed)) return std::nullopt;
            DrillRecording result(seed);
            result.version_ = data.at("version").get<int>();
            if (result.version_ >= 4 && data.size() == 3) {
                // Local recording with no ranked metadata.
            } else if (result.version_ >= 6) {
                return std::nullopt; // Ranked service still accepts only versions 1 to 5.
            } else if (result.version_ >= 2) {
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
                AV_RECORD_FIELDS(AV_READ_FIELD, AV_READ_FIELD, AV_SKIP_SPECIAL)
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
                input.nominalCadence = result.nominal_cadence();
                input.legacyClickCadence = result.version_ < 7;
                input.legacyPrimaryRefire = result.version_ < 8;
                result.inputs_.push_back(input);
            }
            return result;
        } catch (const nlohmann::json::exception& e) {
            if (error) *error = e.what();
            return std::nullopt;
        }
    }

    bool append(std::uint64_t tick, const sim::DrillInput& input)
    {
        if (tick != inputs_.size() || inputs_.size() >= maxInputs ||
            input.nominalCadence != nominal_cadence()) return false;
        inputs_.push_back(input);
        return true;
    }

private:
    [[nodiscard]] std::optional<nlohmann::json> metadata() const
    {
        if (rules_) return std::nullopt;
        nlohmann::json result = {{"version", version_}, {"seed", seed_}, {"inputs", nlohmann::json::array()}};
        if (agent_) {
            if (!valid_metadata(*agent_, *movement_ruleset_)) return std::nullopt;
            result["agent"] = *agent_;
            result["movementRuleset"] = *movement_ruleset_;
        }
        return result;
    }
    static bool valid_input(const sim::DrillInput& input)
    {
        return std::isfinite(input.movement.forward) && std::isfinite(input.movement.strafe) &&
            std::isfinite(input.movement.view.yaw) && std::isfinite(input.movement.view.pitch) &&
            (!input.shotView || (std::isfinite(input.shotView->yaw) && std::isfinite(input.shotView->pitch)));
    }
    static void append_value(std::string& out, unsigned value) { out += std::to_string(value); }
    static void append_value(std::string& out, double value)
    {
        // Use the same formatter as json::dump, including signed zero.
        char buffer[32];
        out.append(buffer, nlohmann::detail::to_chars(buffer, buffer + sizeof(buffer), value));
    }
    static void append_value(std::string& out, const std::optional<int>& value)
    {
        out += value ? std::to_string(*value) : "null";
    }
    static void append_value(std::string& out, const std::optional<sim::ViewAngles>& view)
    {
        if (!view) { out += "null"; return; }
        out += '[';
        append_value(out, view->yaw);
        out += ',';
        append_value(out, view->pitch);
        out += ']';
    }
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
    static std::optional<DrillRecording> from_openvaim(const nlohmann::json& data, std::string* error)
    {
        auto fail = [error](const char* reason) {
            if (error) *error = reason;
            return std::nullopt;
        };
        std::uint32_t seed;
        const auto& inputs = data.at("inputs");
        if (!data.at("version").is_number_integer() || !data.at("rules").is_number_integer() ||
            data.at("version") != 1 || (data.at("rules") != 2 && data.at("rules") != 3)) return fail("Unsupported openVaim replay rules");
        if (!read_field(data.at("doc").at("meta").at("seed"), seed)) return fail("Invalid replay seed");
        if (!inputs.is_array() || inputs.empty() || inputs.size() > maxInputs) return fail("Invalid replay length");
        DrillRecording run(seed, data.at("agent").get<std::string>(), data.at("ruleset").get<std::string>());
        if (!valid_metadata(*run.agent_, *run.movement_ruleset_)) return fail("Invalid replay agent or movement rules");
        run.rules_ = data.at("rules").get<int>();
        if (!data.at("rank").is_null()) run.rank_ = data.at("rank").get<std::string>();
        const auto& launch = data.at("launch");
        for (auto key : {"primary", "secondary", "start"})
            if (!launch.at(key).is_string()) return fail("Invalid replay loadout");
        run.launch_ = launch;
        const auto& stats = data.at("result");
        std::uint64_t count;
        double number;
        for (auto key : {"kills", "shots", "hits", "headshots", "ticks"})
            if (!read_field(stats.at(key), count)) return fail("Invalid replay counters");
        if (stats.at("ticks") != inputs.size() || !read_field(stats.at("time"), number) ||
            !read_field(stats.at("score"), number) || !stats.at("endReason").is_string())
            return fail("Invalid replay result");
        run.result_ = stats;
        const auto& events = data.at("events");
        if (!events.is_array() || events.size() > maxInputs) return fail("Invalid replay events");
        std::size_t previous = 0;
        for (const auto& event : events) {
            std::size_t at;
            if (!read_field(event.at("at"), at) || at < previous || at >= inputs.size()) return fail("Invalid replay event tick");
            previous = at;
            const auto& kind = event.at("kind");
            if (kind == "timer" ? !event.at("paused").is_boolean() :
                kind == "armor" ? !event.at("id").is_string() :
                (kind != "buy" && kind != "equip") || !event.at("weapon").is_string())
                return fail("Invalid replay event");
        }
        run.events_ = events;
        run.inputs_.reserve(inputs.size());
        for (const auto& row : inputs) {
            sim::DrillInput in;
            auto& m = in.movement;
            unsigned flags;
            int zoom = 0;
            if (!row.is_array() || row.size() != 7 || !read_field(row[0], m.view.yaw) ||
                !read_field(row[1], m.view.pitch) || !read_field(row[2], m.forward) || !read_field(row[3], m.strafe) ||
                !read_field(row[4], flags) || flags >= (1u << 18) || (!row[5].is_null() && !read_field(row[5], zoom)) ||
                !read_field(row[6], in.meleeSwingCount)) return fail("Invalid compact replay input");
            if (!row[5].is_null()) in.zoom = zoom;
            // openVaim run-replay-v1 packs these controls in bit order.
            bool* controls[] = {&m.jump, &m.crouch, &m.walk, &in.fire, &in.reload, &in.alternate, &in.inspect,
                &in.inspectHeld, &in.naruKami, &in.kuronamiMelee, &in.ability1, &in.ability1Held, &in.ability2,
                &in.ability3, &in.ultimate, &in.glide, &in.weaponSelect, &m.use};
            for (auto* control : controls) {
                *control = (flags & 1) != 0;
                flags >>= 1;
            }
            run.inputs_.push_back(in);
        }
        return run;
    }
    int version_ = 1;
    int rules_ = 0;
    std::optional<std::string> rank_;
    nlohmann::json launch_, result_, events_ = nlohmann::json::array();
    std::uint32_t seed_;
    std::optional<std::string> agent_;
    std::optional<std::string> movement_ruleset_;
    std::vector<sim::DrillInput> inputs_;
};

#undef AV_RECORD_FIELDS
#undef AV_SKIP_SPECIAL

}
