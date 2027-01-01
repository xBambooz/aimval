#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace av::render_mt {

enum class Mode { legacy, cpu_parallel, deferred_experimental };
enum class Stage : std::uint32_t {
    visibility = 1u << 0, packets = 1u << 1, animation = 1u << 2,
    effects = 1u << 3, deferred_recording = 1u << 4
};
using StageMask = std::uint32_t;
constexpr StageMask bit(Stage stage) noexcept { return static_cast<StageMask>(stage); }
inline constexpr StageMask cpu_stages = bit(Stage::visibility) | bit(Stage::packets) |
    bit(Stage::animation) | bit(Stage::effects);
inline constexpr StageMask all_stages = cpu_stages | bit(Stage::deferred_recording);

struct Config {
    Mode mode{Mode::legacy};
    StageMask stages{};
    bool operator==(const Config&) const = default;
};

[[nodiscard]] constexpr bool valid(Config c) noexcept {
    switch (c.mode) {
    case Mode::legacy: return c.stages == 0;
    case Mode::cpu_parallel: return (c.stages & ~cpu_stages) == 0;
    case Mode::deferred_experimental: return (c.stages & ~all_stages) == 0;
    }
    return false;
}
[[nodiscard]] constexpr bool enabled(Config c, Stage s) noexcept {
    const auto mask = bit(s);
    return valid(c) && mask != 0 && (mask & (mask - 1)) == 0 &&
           (c.stages & mask) != 0;
}
[[nodiscard]] constexpr std::string_view mode_name(Mode mode) noexcept {
    switch (mode) {
    case Mode::legacy: return "legacy";
    case Mode::cpu_parallel: return "cpu_parallel";
    case Mode::deferred_experimental: return "deferred_experimental";
    }
    return "invalid";
}

// Canonical wire format: mode:decimal-stage-mask. No whitespace or aliases.
[[nodiscard]] inline std::string serialize(Config c) {
    return std::string(mode_name(c.mode)) + ":" + std::to_string(c.stages);
}
[[nodiscard]] inline std::optional<Config> parse(std::string_view text) noexcept {
    const auto colon = text.find(':');
    if (colon == text.npos) return std::nullopt;
    Config c;
    const auto mode = text.substr(0, colon);
    if (mode == "legacy") c.mode = Mode::legacy;
    else if (mode == "cpu_parallel") c.mode = Mode::cpu_parallel;
    else if (mode == "deferred_experimental") c.mode = Mode::deferred_experimental;
    else return std::nullopt;
    const auto digits = text.substr(colon + 1);
    if (digits.empty() || (digits.size() > 1 && digits.front() == '0')) return std::nullopt;
    for (char ch : digits) {
        if (ch < '0' || ch > '9') return std::nullopt;
        c.stages = c.stages * 10u + static_cast<unsigned>(ch - '0');
        if (c.stages > all_stages) return std::nullopt;
    }
    return valid(c) ? std::optional{c} : std::nullopt;
}

enum class Fallback { none, invalid_request, serial_pipeline, stage_unavailable };
struct Resolution {
    Config requested{}, effective{};
    Fallback reason{Fallback::none};
};
// installed is a runtime capability mask, zero until phase integration.
// --pipeline lowest takes precedence; never silently switch the old pipeline.
[[nodiscard]] constexpr Resolution resolve(Config request, bool threaded,
                                            StageMask installed = 0) noexcept {
    if (!valid(request)) return {request, {}, Fallback::invalid_request};
    if (request.mode == Mode::legacy) return {request, {}, Fallback::none};
    if (!threaded) return {request, {}, Fallback::serial_pipeline};
    if ((request.stages & ~installed) != 0 || request.stages == 0)
        return {request, {}, Fallback::stage_unavailable};
    return {request, request, Fallback::none};
}
// Live selection is separate from the generic prototype contract: only
// integrated CPU stages are eligible, and deferred mode remains unavailable.
[[nodiscard]] constexpr Resolution resolve_live(std::optional<Config> request, bool threaded,
                                                 StageMask installed) noexcept {
    const auto supported = installed & cpu_stages;
    const auto chosen = request.value_or(supported
        ? Config{Mode::cpu_parallel, supported} : Config{});
    if (threaded && valid(chosen) && chosen.mode == Mode::deferred_experimental)
        return {chosen, {}, Fallback::stage_unavailable};
    return resolve(chosen, threaded, supported);
}

[[nodiscard]] constexpr std::string_view fallback_name(Fallback reason) noexcept {
    switch (reason) {
    case Fallback::none: return "none";
    case Fallback::invalid_request: return "invalid_request";
    case Fallback::serial_pipeline: return "serial_pipeline";
    case Fallback::stage_unavailable: return "stage_unavailable";
    }
    return "unknown";
}

} // namespace av::render_mt
