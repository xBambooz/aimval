#pragma once

#include "confirmed_hit_attachment.hpp"
#include "av/net/moves.hpp"
#include "av/net/rewind_limits.hpp"
#include "av/sim/drill_body.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <span>
#include <string_view>

namespace aimval {

[[nodiscard]] inline constexpr bool predicted_world_spark_setting(std::string_view value) noexcept
{
    // Public production default. Explicit zero is the developer rollback.
    return value != "0";
}

[[nodiscard]] inline bool predicted_world_spark_enabled()
{
    static const bool enabled = [] {
        const char* value = std::getenv("AIMVAL_PREDICTED_WORLD_SPARK");
        return predicted_world_spark_setting(value ? std::string_view(value) : std::string_view{});
    }();
    return enabled;
}

// Reject displayed geometry older than the same visible-shot age cap used
// by server rewind. This is only an extra visual guard, not adjudication.
[[nodiscard]] inline constexpr bool predicted_spark_view_fresh(
    std::uint64_t now, const av::net::ShotView& view) noexcept
{
    if (view.tick > now || now - view.tick > av::net::rewindHistoryTicks ||
        (view.tick == now && view.fraction)) return false;
    return (now - view.tick) * av::net::rewindFractionUnits - view.fraction
        <= av::net::maxRewindAgeQ16;
}

// Exact successfully presented Duel view, with the locally rendered hitbox
// snapshot rather than a later simulation pose. This is not authority.
struct DisplayedDuelTarget {
    ConfirmedHitAttachment life;
    av::net::ShotView view;
    std::uint64_t viewer{};
    std::uint32_t map_generation{}, map_doors{};
    av::sim::DrillBodies::Shapes shapes{};
    std::size_t count{};

    [[nodiscard]] bool matches(const ConfirmedHitAttachment& expected, std::uint64_t local_player,
                               std::uint32_t map, std::uint32_t doors,
                               const std::optional<av::net::ShotView>& shown) const noexcept
    {
        return life == expected && viewer == local_player && map_generation == map &&
            map_doors == doors && shown && view == *shown && count && count <= shapes.size();
    }
    [[nodiscard]] std::span<const av::sim::HitShape> hit_shapes() const noexcept
    {
        return count <= shapes.size() ? std::span<const av::sim::HitShape>(shapes.data(), count)
                                      : std::span<const av::sim::HitShape>{};
    }
};

struct PredictedWorldSpark {
    av::sim::Vec3 point{};
    double seconds{};
};

struct PredictedSparkShot {
    std::uint64_t viewer{};
    std::uint32_t generation{}, round{}, shot{};
    constexpr bool operator==(const PredictedSparkShot&) const = default;
};

// Covers retries well beyond the move redundancy window. No heap growth.
class PredictedSparkDedup {
public:
    [[nodiscard]] constexpr bool begin(PredictedSparkShot shot) noexcept
    {
        if (!shot.viewer) return false;
        for (const auto& seen : recent_) if (seen && *seen == shot) return false;
        recent_[next_++ % recent_.size()] = shot;
        return true;
    }
    constexpr void clear() noexcept { recent_ = {}; next_ = 0; }
private:
    std::array<std::optional<PredictedSparkShot>, 128> recent_{};
    std::size_t next_{};
};

// Separate bounded, allocation-free visual state. A prediction never enters
// the confirmed hit, audio, scoreboard or combat report paths.
class PredictedWorldSparks {
public:
    static constexpr std::size_t capacity = 64;
    // Visual tuning for AimVal's neutral spark, not claimed Riot constants.
    static constexpr double lifetime = .065;

    [[nodiscard]] bool begin(PredictedSparkShot shot) noexcept { return dedup_.begin(shot); }
    void push(PredictedWorldSpark spark) noexcept
    {
        if (size_ == sparks_.size()) {
            // Drop oldest visual only; never discard a confirmation to make room.
            for (std::size_t i = 1; i < size_; ++i) sparks_[i - 1] = sparks_[i];
            --size_;
        }
        sparks_[size_++] = spark;
    }
    void expire(double seconds) noexcept
    {
        std::size_t out = 0;
        for (std::size_t i = 0; i < size_; ++i) {
            const auto age = seconds - sparks_[i].seconds;
            if (age >= 0 && age < lifetime) sparks_[out++] = sparks_[i];
        }
        size_ = out;
    }
    void stop() noexcept { size_ = 0; }
    void clear() noexcept { size_ = 0; dedup_.clear(); }
    [[nodiscard]] std::span<const PredictedWorldSpark> sparks() const noexcept
    {
        return {sparks_.data(), size_};
    }
private:
    std::array<PredictedWorldSpark, capacity> sparks_{};
    std::size_t size_{};
    PredictedSparkDedup dedup_;
};

// Embedded only while a frame has active sparks; inactive frame moves do
// not copy or initialize the fixed-capacity payload.
struct PredictedSparkFrame {
    std::array<PredictedWorldSpark, PredictedWorldSparks::capacity> entries;
    std::size_t count{};
    [[nodiscard]] std::span<const PredictedWorldSpark> sparks() const noexcept
    { return {entries.data(), count}; }
};

// Reuse the already-resolved local wall-only pellet. Conservative policy:
// don't predict an actor spark through any world contact (even penetrable
// cover), behind the pellet's range/stop, or at ambiguous/equal wall distance.
// The final world query also rejects solid geometry not present in its holes.
template<class RayShape, class SolidBlocked>
[[nodiscard]] std::optional<av::sim::Vec3> predicted_world_contact(
    const av::sim::PelletResult& pellet, std::span<const av::sim::HitShape> shapes,
    RayShape&& ray_shape, SolidBlocked&& solid_blocked)
{
    const auto finite = [](av::sim::Vec3 v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    };
    const auto dot = [](av::sim::Vec3 a, av::sim::Vec3 b) {
        return a.x*b.x + a.y*b.y + a.z*b.z;
    };
    if (!finite(pellet.origin) || !finite(pellet.direction) ||
        std::abs(dot(pellet.direction, pellet.direction) - 1) > 1e-4 ||
        std::isnan(pellet.range) || pellet.range <= 0) return {};
    double limit = pellet.range;
    if (pellet.first) {
        if (pellet.first->actor || !std::isfinite(pellet.first->distance) ||
            pellet.first->distance <= 0) return {};
        if (pellet.first->distance < limit) limit = pellet.first->distance;
    }
    for (const auto& wall : pellet.holes) {
        if (!finite(wall.point)) return {};
        const double distance = dot(wall.point - pellet.origin, pellet.direction);
        if (distance <= 0) return {};
        if (distance < limit) limit = distance;
    }
    // World geometry wins ties; only positive, finite intersection distances.
    std::optional<double> closest;
    for (const auto& shape : shapes) {
        const auto hit = ray_shape(pellet.origin, pellet.direction, shape);
        if (hit && std::isfinite(*hit) && *hit > 0 && *hit < limit &&
            (!closest || *hit < *closest)) closest = *hit;
    }
    if (!closest || solid_blocked(pellet.origin, pellet.direction, *closest)) return {};
    return pellet.origin + pellet.direction * *closest;
}

} // namespace aimval
